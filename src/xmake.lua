target("zkppconf")
    set_kind("phony")
    set_configdir("$(projectdir)/include/zkpp")
    add_configfiles("config.hpp.in")

target("zkpp")
    set_kind("static")
    add_files("*.cpp")
    add_packages("asio", "stdexec")
