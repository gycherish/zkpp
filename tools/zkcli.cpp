#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <list>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>
#include <argparse/argparse.hpp>
#include <asio.hpp>
#include <exec/async_scope.hpp>
#include <exec/asio/use_sender.hpp>
#include <exec/at_coroutine_exit.hpp>
#include <exec/task.hpp>
#include <exec/when_any.hpp>
#include <stdexec/execution.hpp>
#include "zkpp/config.hpp"
#include "zkpp/client.hpp"
#include "zkpp/types.hpp"
#include "line_reader.hpp"

namespace {

inline constexpr std::string_view prog = "zkcli";
inline constexpr std::string_view prompt = "zkcli> ";

std::string fmt_data(std::span<const std::uint8_t> data) {
    if (data.empty()) {
        return "(empty)";
    }
    bool printable = std::ranges::all_of(data, [](std::uint8_t b) {
        return (b >= 0x20 && b <= 0x7E) || b == '\n' || b == '\t';
    });
    if (printable) {
        return std::string{reinterpret_cast<const char*>(data.data()), data.size()};
    }
    std::ostringstream s;
    s << "<binary " << data.size() << " bytes>";
    return s.str();
}

std::string_view event_type_str(zkpp::event_type t) noexcept {
    using et = zkpp::event_type;
    switch (t) {
    case et::none: return "none";
    case et::node_created: return "node_created";
    case et::node_deleted: return "node_deleted";
    case et::node_data_changed: return "node_data_changed";
    case et::node_children_changed: return "node_children_changed";
    }
    return "?";
}

std::string_view session_state_str(zkpp::session_state s) noexcept {
    using ss = zkpp::session_state;
    switch (s) {
    case ss::closed: return "closed";
    case ss::connecting: return "connecting";
    case ss::connected: return "connected";
    case ss::expired: return "expired";
    }
    return "?";
}

std::string perms_str(zkpp::acl_perm p) {
    using P = zkpp::acl_perm;
    if (static_cast<std::int32_t>(p) == static_cast<std::int32_t>(P::all)) {
        return "all";
    }
    auto has = [&](P bit) {
        return (static_cast<std::int32_t>(p) & static_cast<std::int32_t>(bit)) != 0;
    };
    std::string s;
    if (has(P::read))   s += 'r';
    if (has(P::write))  s += 'w';
    if (has(P::create)) s += 'c';
    if (has(P::remove)) s += 'd';
    if (has(P::admin))  s += 'a';
    return s.empty() ? "none" : s;
}

zkpp::acl_perm parse_perms(std::string_view s) {
    using P = zkpp::acl_perm;
    if (s == "all") {
        return P::all;
    }
    P result = P::none;
    for (char c : s) {
        switch (c) {
        case 'r': result |= P::read;   break;
        case 'w': result |= P::write;  break;
        case 'c': result |= P::create; break;
        case 'd': result |= P::remove; break;
        case 'a': result |= P::admin;  break;
        default:
            throw std::runtime_error{std::string{"unknown perm char: "} + c};
        }
    }
    return result;
}

void print_stat(std::ostream& out, const zkpp::stat_info& s) {
    out << "  czxid:           " << s.czxid << "\n"
        << "  mzxid:           " << s.mzxid << "\n"
        << "  ctime:           " << s.ctime.count() << " ms\n"
        << "  mtime:           " << s.mtime.count() << " ms\n"
        << "  version:         " << s.version << "\n"
        << "  cversion:        " << s.cversion << "\n"
        << "  aversion:        " << s.aversion << "\n"
        << "  ephemeral_owner: " << s.ephemeral_owner << "\n"
        << "  data_length:     " << s.data_length << "\n"
        << "  num_children:    " << s.num_children << "\n"
        << "  pzxid:           " << s.pzxid << "\n";
}

std::span<const std::uint8_t> as_bytes(std::string_view s) noexcept {
    return {reinterpret_cast<const std::uint8_t*>(s.data()), s.size()};
}

zkpp::create_mode pick_create_mode(bool persistent, bool sequential) noexcept {
    using m = zkpp::create_mode;
    if (persistent && sequential) return m::persistent_sequential;
    if (persistent)               return m::persistent;
    if (sequential)              return m::ephemeral_sequential;
    return m::ephemeral;
}

// Resolve a command's payload from either the inline `data` positional or
// the `--file` source. Both supplied at once is rejected as a typo. `cmd` is
// the command's display name, used only in error messages.
std::string read_data_arg(const argparse::ArgumentParser& p, std::string_view cmd) {
    auto file_path = p.get<std::string>("--file");
    const bool inline_given = p.is_used("data");
    const bool file_given = !file_path.empty();
    if (inline_given && file_given) {
        throw std::runtime_error{
            std::string{cmd} + ": <data> and --file are mutually exclusive"};
    }
    if (!file_given) {
        return p.get<std::string>("data");
    }
    std::ifstream in{file_path, std::ios::binary};
    if (!in) {
        throw std::runtime_error{
            std::string{cmd} + ": cannot open file: " + file_path};
    }
    auto sz = std::filesystem::file_size(file_path);
    std::string contents;
    contents.resize(sz);
    if (sz > 0 && !in.read(contents.data(), static_cast<std::streamsize>(sz))) {
        throw std::runtime_error{
            std::string{cmd} + ": read failed: " + file_path};
    }
    return contents;
}

// One ZK operation, declared as data. `configure` wires the subcommand's
// arguments; `run` reads them back and drives the client. The same table
// backs one-shot argv parsing and per-line REPL parsing, so adding a command
// means appending one factory below rather than touching a dispatch switch.
struct command {
    std::string name;
    std::string description;
    std::function<void(argparse::ArgumentParser&)> configure;
    std::function<exec::task<void>(zkpp::client&, const argparse::ArgumentParser&, std::ostream&)> run;
};

command cmd_get() {
    return {
        "get",
        "read a node's data and stat",
        [](argparse::ArgumentParser& p) {
            p.add_argument("path").help("node path");
            p.add_argument("-w", "--watch").flag().help("set a one-shot watch");
        },
        [](zkpp::client& c, const argparse::ArgumentParser& p,
           std::ostream& out) -> exec::task<void> {
            auto node = co_await c.get(p.get<std::string>("path"), p.get<bool>("--watch"));
            out << "data: " << fmt_data(node.data) << "\nstat:\n";
            print_stat(out, node.stat);
        },
    };
}

command cmd_set() {
    return {
        "set",
        "write data to an existing node",
        [](argparse::ArgumentParser& p) {
            p.add_argument("path").help("node path");
            p.add_argument("data")
                .nargs(argparse::nargs_pattern::optional)
                .default_value(std::string{})
                .help("inline data to write (omit when using --file)");
            p.add_argument("-f", "--file")
                .default_value(std::string{})
                .help("read data from this file instead of the inline argument");
        },
        [](zkpp::client& c, const argparse::ArgumentParser& p,
           std::ostream& out) -> exec::task<void> {
            auto data = read_data_arg(p, "set");
            co_await c.set(p.get<std::string>("path"), as_bytes(data), zkpp::any_version);
            out << "ok\n";
        },
    };
}

command cmd_create() {
    return {
        "create",
        "create a node (ephemeral by default)",
        [](argparse::ArgumentParser& p) {
            p.add_argument("path").help("node path to create");
            p.add_argument("data")
                .nargs(argparse::nargs_pattern::optional)
                .default_value(std::string{})
                .help("initial data, written after create (omit when using --file)");
            p.add_argument("-f", "--file")
                .default_value(std::string{})
                .help("read initial data from this file instead of the inline argument");
            p.add_argument("-p", "--persistent").flag().help("create a persistent node");
            p.add_argument("-s", "--sequential").flag().help("create a sequential node");
        },
        [](zkpp::client& c, const argparse::ArgumentParser& p,
           std::ostream& out) -> exec::task<void> {
            auto data = read_data_arg(p, "create");
            auto mode = pick_create_mode(p.get<bool>("--persistent"), p.get<bool>("--sequential"));
            auto created = co_await c.create(p.get<std::string>("path"), mode);
            // create itself carries no data; write it separately if provided.
            // This is not atomic with the create -- acceptable for a CLI.
            if (!data.empty()) {
                co_await c.set(created, as_bytes(data), zkpp::any_version);
            }
            out << "created: " << created << "\n";
        },
    };
}

command cmd_delete() {
    return {
        "delete",
        "delete a node",
        [](argparse::ArgumentParser& p) {
            p.add_argument("path").help("node path to delete");
            p.add_argument("--version")
                .scan<'i', int>()
                .default_value(-1)
                .help("expected data version, -1 to skip the check");
        },
        [](zkpp::client& c, const argparse::ArgumentParser& p,
           std::ostream& out) -> exec::task<void> {
            co_await c.remove(p.get<std::string>("path"),
                              static_cast<zkpp::version_t>(p.get<int>("--version")));
            out << "ok\n";
        },
    };
}

command cmd_exists() {
    return {
        "exists",
        "test whether a node exists",
        [](argparse::ArgumentParser& p) {
            p.add_argument("path").help("node path");
            p.add_argument("-w", "--watch").flag().help("set a one-shot watch");
        },
        [](zkpp::client& c, const argparse::ArgumentParser& p,
           std::ostream& out) -> exec::task<void> {
            bool present = co_await c.exists(p.get<std::string>("path"), p.get<bool>("--watch"));
            out << (present ? "true\n" : "false\n");
        },
    };
}

command cmd_ls() {
    return {
        "ls",
        "list a node's children",
        [](argparse::ArgumentParser& p) {
            p.add_argument("path").help("node path");
            p.add_argument("-w", "--watch").flag().help("set a one-shot watch");
        },
        [](zkpp::client& c, const argparse::ArgumentParser& p,
           std::ostream& out) -> exec::task<void> {
            auto kids = co_await c.children(p.get<std::string>("path"), p.get<bool>("--watch"));
            for (const auto& k : kids) {
                out << k << "\n";
            }
        },
    };
}

command cmd_get_acl() {
    return {
        "get-acl",
        "read a node's acl list",
        [](argparse::ArgumentParser& p) {
            p.add_argument("path").help("node path");
        },
        [](zkpp::client& c, const argparse::ArgumentParser& p,
           std::ostream& out) -> exec::task<void> {
            auto acls = co_await c.get_acl(p.get<std::string>("path"));
            for (std::size_t i = 0; i < acls.size(); ++i) {
                out << "[" << i << "] perms=" << perms_str(acls[i].perms)
                    << " scheme=" << acls[i].scheme
                    << " id=" << acls[i].id << "\n";
            }
        },
    };
}

command cmd_set_acl() {
    return {
        "set-acl",
        "replace a node's acl with a single entry",
        [](argparse::ArgumentParser& p) {
            p.add_argument("path").help("node path");
            p.add_argument("perms").help("permission flags: any of rwcda, or 'all'");
            p.add_argument("scheme").help("auth scheme, e.g. world / digest / ip");
            p.add_argument("id").help("scheme-specific id, e.g. anyone");
            p.add_argument("--version")
                .scan<'i', int>()
                .default_value(-1)
                .help("expected acl version, -1 to skip the check");
        },
        [](zkpp::client& c, const argparse::ArgumentParser& p,
           std::ostream& out) -> exec::task<void> {
            std::array<zkpp::acl, 1> list{zkpp::acl{
                .perms = parse_perms(p.get<std::string>("perms")),
                .scheme = p.get<std::string>("scheme"),
                .id = p.get<std::string>("id"),
            }};
            co_await c.set_acl(p.get<std::string>("path"), list,
                               static_cast<zkpp::version_t>(p.get<int>("--version")));
            out << "ok\n";
        },
    };
}

command cmd_auth() {
    return {
        "auth",
        "add a digest auth identity",
        [](argparse::ArgumentParser& p) {
            p.add_argument("user").help("digest username");
            p.add_argument("password").help("digest password");
        },
        [](zkpp::client& c, const argparse::ArgumentParser& p,
           std::ostream& out) -> exec::task<void> {
            co_await c.add_digest_auth(p.get<std::string>("user"), p.get<std::string>("password"));
            out << "ok\n";
        },
    };
}

struct cli_tree {
    argparse::ArgumentParser top;
    std::map<std::string, std::unique_ptr<argparse::ArgumentParser>> subs;
    std::list<command> cmds;

    cli_tree() : top{std::string{prog}, std::string{zkpp::version},
                     argparse::default_arguments::all, false} {
        cmds = {
            cmd_get(),
            cmd_set(),
            cmd_create(),
            cmd_delete(),
            cmd_exists(),
            cmd_ls(),
            cmd_get_acl(),
            cmd_set_acl(),
            cmd_auth(),
        };
        add_global_options();
        for (const auto& cmd : cmds) {
            auto parser = std::make_unique<argparse::ArgumentParser>(cmd.name, "", argparse::default_arguments::help, false);
            parser->add_description(cmd.description);
            cmd.configure(*parser);
            top.add_subparser(*parser);
            subs[cmd.name] = std::move(parser);
        }
    }

    void add_global_options() {
        top.add_argument("-s", "--servers")
            .default_value("127.0.0.1:2181")
            .help("ZK connect string, e.g. 127.0.0.1:2181");
        top.add_argument("--session-timeout")
            .scan<'i', int>()
            .default_value(30'000)
            .help("proposed session timeout in ms");
        top.add_argument("--conn-timeout")
            .scan<'i', int>()
            .default_value(5'000)
            .help("per-attempt connect/handshake timeout in ms");
        top.add_argument("--read-only")
            .flag()
            .help("tolerate read-only mode when quorum is lost");
    }

    zkpp::client_config get_client_config() {
        zkpp::client_config zk_cfg;
        zk_cfg.servers = top.get<std::string>("--servers");
        zk_cfg.session_timeout = std::chrono::milliseconds{top.get<int>("--session-timeout")};
        zk_cfg.conn_timeout = std::chrono::milliseconds{top.get<int>("--conn-timeout")};
        zk_cfg.read_only = top.get<bool>("--read-only");
        return zk_cfg;
    }

    std::optional<command> check_cmd() {
        for (const auto& cmd : cmds) {
            if (top.is_subcommand_used(cmd.name)) {
                return cmd;
            }
        }
        return {};
    }
};

exec::task<void> event_printer(zkpp::client& zk) {
    try {
        while (true) {
            zkpp::event ev = co_await zk.next_event();
            std::ostringstream s;
            if (ev.type == zkpp::event_type::none) {
                s << "[state] " << session_state_str(ev.state) << "\n";
            }
            else {
                s << "[event] " << event_type_str(ev.type) << " " << ev.path << "\n";
            }
            std::cout << s.str() << std::flush;
        }
    }
    catch (const std::system_error&) {
        // next_event throws errc::closed once the terminal event is consumed;
        // stop the loop so this task finishes and its scope can drain.
    }
}

exec::task<void> run_interactive(asio::io_context& ctx, exec::async_scope& scope, cli_tree& cli, zkpp::client& zk) {
    scope.spawn(event_printer(zk));
    line_reader reader{ctx};
    auto stop_token = co_await stdexec::get_stop_token();
    while (!stop_token.stop_requested()) {
        std::cout << prompt << std::flush;
        std::optional<std::string> line = co_await reader.read_line();
        if (!line) {
            break;  // stdin reached EOF or the read was cancelled on shutdown
        }
        std::istringstream iss(*line);
        std::vector<std::string> tokens;
        for (std::string t; iss >> t; ) tokens.push_back(std::move(t));
        if (tokens.empty()) continue;
        std::vector<std::string> argv;
        argv.reserve(tokens.size() + 1);
        argv.emplace_back(prog);
        argv.insert(argv.end(), std::make_move_iterator(tokens.begin()), std::make_move_iterator(tokens.end()));
        try {
            cli.top.clear_for_reparse();
            cli.top.parse_args(argv);
        }
        catch (const std::exception& e) {
            std::cerr << e.what() << "\n";
            continue;
        }
        auto cmd = cli.check_cmd();
        if (!cmd) {
            continue;
        }
        try {
            co_await cmd->run(zk, *cli.subs[cmd->name], std::cout);
        }
        catch (const std::exception& e) {
            std::cerr << "error: " << e.what() << "\n";
        }
    }
}

exec::task<void> run(asio::io_context& ctx, exec::async_scope& scope, cli_tree& cli, zkpp::client& zk) {
    try {
        co_await zk.connect();
        co_await exec::at_coroutine_exit([&]()-> exec::task<void> {
            zk.close();
            co_return;
        });
        auto body = [&]() -> exec::task<void> {
            auto cmd = cli.check_cmd();
            if (cmd) {
                co_await cmd->run(zk, *cli.subs[cmd->name], std::cout);
            }
            else {
                co_await run_interactive(ctx, scope, cli, zk);
            }
        };
        co_await exec::when_any(zk.run(), body());
    }
    catch (const std::exception& e) {
        std::cerr << prog << ": " << e.what() << "\n";
    }
}

} // namespace

int main(int argc, char** argv) {
    try {
        cli_tree cli;
        cli.top.parse_args(argc, argv);
        if (cli.top.is_used("--help") || cli.top.is_used("--version")) {
            return EXIT_SUCCESS;  // -h/-v already printed via their action
        }

        asio::io_context ctx;
        exec::async_scope scope;
        asio::signal_set signals{ctx, SIGINT, SIGTERM};
        auto zk_cfg = cli.get_client_config();
        zkpp::client zk{ctx, zk_cfg};

        auto stop = [&]() {
            signals.cancel();
            scope.request_stop();
            zk.close();
        };
        
        asio::post(ctx, [&] {
            scope.spawn(signals.async_wait(exec::asio::use_sender)
            | stdexec::then([&](auto&& sig) { 
                std::cout << "signal " << sig << " received, stop()" << std::endl;
                stop();
            })
            | stdexec::upon_error([&](auto&&) noexcept { }));
        });

        asio::post(ctx, [&] {
            scope.spawn(run(ctx, scope, cli, zk)
            | stdexec::then([&]() { stop(); })
            | stdexec::upon_error([&](auto&&) noexcept { stop(); }));
        });

        ctx.run();
        stdexec::sync_wait(scope.on_empty());
        return EXIT_SUCCESS;
    }
    catch (const std::exception& e) {
        std::cerr << e.what() << std::endl;
        return EXIT_FAILURE;
    }
}
