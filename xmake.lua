set_xmakever("3.0.0")
add_rules("mode.release", "mode.debug")
add_repositories("levimc-repo https://github.com/LiteLDev/xmake-repo.git")

option("with_mod")
    set_default(true)
    set_showmenu(true)
    set_description("Build the Windows LeviLamina client mod")
option_end()

add_requires("nlohmann_json v3.12.0")

if has_config("with_mod") then
    add_requires("levilamina 26.60.14", {configs = {target_type = "client"}})
    add_requires("levibuildscript 0.6.2")

    target("Strontium")
        set_kind("shared")
        set_languages("c++20")
        set_toolchains("clang-cl")
        set_runtimes("MD")
        set_symbols("debug")
        add_shflags("/PDBALTPATH:Strontium.pdb", {force = true})
        add_defines("NOMINMAX", "UNICODE", "_HAS_CXX23=1", "LL_PLAT_C")
        add_cxflags("/utf-8")
        add_syslinks("dbghelp", "pdh", "psapi", "winmm", "user32")
        add_includedirs("src")
        add_files("src/core/*.cpp", "src/mod/*.cpp")
        add_packages("levilamina", "nlohmann_json")
        add_rules("@levibuildscript/linkrule")
        add_rules("@levibuildscript/modpacker", {modVersion = "1.1.0", modPlatform = "client"})
        after_build(function ()
            local out = path.join(os.projectdir(), "bin", "Strontium")
            os.mkdir(out)
            os.cp(path.join(os.projectdir(), "modmenu.json"), out)
            if os.isfile(path.join(os.projectdir(), "LICENSE")) then
                os.cp(path.join(os.projectdir(), "LICENSE"), path.join(out, "LICENSE"))
            end
            if os.isfile(path.join(os.projectdir(), "assets", "icon.png")) then
                os.cp(path.join(os.projectdir(), "assets", "icon.png"), path.join(out, "icon.png"))
            end
        end)
    target_end()
end

target("strontium_tests")
    set_kind("binary")
    set_default(not has_config("with_mod"))
    set_languages("c++20")
    add_cxflags("/utf-8", {tools = {"cl", "clang_cl"}})
    add_includedirs("src")
    add_files("src/core/*.cpp", "tests/CoreTests.cpp")
    add_packages("nlohmann_json")
