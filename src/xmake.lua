target("zkppconf")
    set_kind("phony")
    set_configdir("$(projectdir)/include/zkpp")
    add_configfiles("config.hpp.in")

target("zkpp")
    set_kind("static")
    add_files("*.cpp")
    add_packages("asio", "stdexec")
    if is_plat("windows", "mingw") then
        add_defines("_WIN32_WINNT=0x0501")
        add_syslinks("ws2_32", "mswsock")
    end
    if is_plat("mingw") then
        add_ldflags("-static", {force = true})
    end
