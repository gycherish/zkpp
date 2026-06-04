set_xmakever("3.0.0")
set_project("zkpp")
set_version("0.1.0", {build = "%Y%m%d"})
set_languages("c++23")
set_encodings("utf-8")
set_warnings("all", "error")

option("with-iouring")
    set_default(true)
    set_showmenu(true)
    set_description("Enable io_uring support when doing async file io on linux, if false, use libaio")
option_end()

add_repositories("repo https://gitee.com/gycherish/xrepo.git")
add_requires("catch2", "spdlog", "stdexec", "argparse")
local has_iouring = true
if not get_config("with-iouring") then
    has_iouring = false
end
add_requires("asio v1.36.0", {configs = {["with-iouring"] = has_iouring}})

add_rules("mode.debug", "mode.release")
add_includedirs("include")
add_cxxflags("-Wno-maybe-uninitialized")

includes("src")
includes("tests")
includes("tools")
