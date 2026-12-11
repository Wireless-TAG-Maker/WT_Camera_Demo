# Keep IDF's debug symbols when a developer explicitly selects a debug profile.
if(BOOTLOADER_BUILD)
    if(CONFIG_BOOTLOADER_COMPILER_OPTIMIZATION_DEBUG)
        return()
    endif()
elseif(CONFIG_COMPILER_OPTIMIZATION_DEBUG OR CONFIG_COMPILER_OPTIMIZATION_NONE)
    return()
endif()

# IDF 6.1 adds these options independently of the selected optimization level.
idf_build_get_property(factory_compile_options COMPILE_OPTIONS)
list(REMOVE_ITEM factory_compile_options "-gdwarf-4" "-ggdb")
idf_build_set_property(COMPILE_OPTIONS "${factory_compile_options}")
# Precompiled libraries can still contribute DWARF when linking the final ELF.
idf_build_set_property(LINK_OPTIONS "-Wl,--strip-debug" APPEND)
