-- include subprojects
includes("lib/commonlibsse-ng")

-- set project constants
set_project("DynamicHelmetHair")
set_version("1.2.2")
set_license("GPL-3.0")
set_languages("c++23")
set_warnings("allextra")

-- add common rules
add_rules("mode.debug", "mode.release", "mode.releasedbg")
add_rules("plugin.vsxmake.autoupdate")

-- define targets
target("DynamicHelmetHair")
    add_rules("commonlibsse-ng.plugin", {
        name = "Dynamic Helmet Hair",
        author = "Dynamic Helmet Hair",
        description = "Universal SKSE plugin keeping hair visible and non-clipping under open headgear"
    })

    -- add src files
    add_files("src/**.cpp")
    add_headerfiles("src/**.h")
    add_includedirs("src")
    set_pcxxheader("src/pch.h")

    after_build(function(target)
        local deploy_dir = [[F:\Facti\mods\HairHelmetFix_Dev\SKSE\Plugins]]
        if not os.isdir(deploy_dir) then
            print("Note: Deploy directory not present, skipping local dev copy: " .. deploy_dir)
            return
        end

        local dll = target:targetfile()
        local pdb = target:symbolfile()
        local ini = path.join(os.projectdir(), "config", "DynamicHelmetHair.ini")

        if not os.isfile(dll) then
            raise("Built DLL not found: %s", dll)
        end
        if not os.isfile(ini) then
            raise("Config INI not found: %s", ini)
        end

        os.cp(dll, deploy_dir)
        print("Copied DLL -> " .. path.join(deploy_dir, path.filename(dll)))
        if pdb and os.isfile(pdb) then
            os.cp(pdb, deploy_dir)
            print("Copied PDB -> " .. path.join(deploy_dir, path.filename(pdb)))
        end

        local dest_ini = path.join(deploy_dir, path.filename(ini))
        if not os.isfile(dest_ini) then
            os.cp(ini, deploy_dir)
            print("Copied INI -> " .. dest_ini)
        else
            print("Kept existing INI -> " .. dest_ini)
        end
    end)

-- Isolated ownership-policy regression test; does not require a game process.
target("HeadgearAppearanceGuardTest")
    set_kind("binary")
    set_languages("c++23")
    add_files("tests/HeadgearAppearanceGuardTest.cpp")
    add_includedirs("src")
target_end()
