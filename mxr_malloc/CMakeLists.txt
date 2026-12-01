# ============================================================
#  1. Select source files based on integration mode
# ============================================================
set(MXR_SRCS "mxr_malloc.c")

if(CONFIG_MXR_INTEGRATION_WRAP)
    list(APPEND MXR_SRCS "mxr_heap_wrap.c")
elseif(CONFIG_MXR_INTEGRATION_COMPAT)
    list(APPEND MXR_SRCS "mxr_heap_compat.c")
elseif(CONFIG_MXR_INTEGRATION_PORT)
    list(APPEND MXR_SRCS "mxr_heap_compat.c" "mxr_heap_port.c")
endif()

# FIX(R3): поддержка обеих раскладок: с подкаталогами include/ и ld/
# и «плоской» (все файлы в корне компонента, как в mxr_malloc_fixed_1.zip).
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/include/mxr_malloc.h")
    set(_MXR_INC_DIR "include")
else()
    set(_MXR_INC_DIR ".")
endif()
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/ld/mxr_sections.lf")
    set(_MXR_LDFRAG "ld/mxr_sections.lf")
else()
    set(_MXR_LDFRAG "mxr_sections.lf")
endif()

idf_component_register(
    SRCS ${MXR_SRCS}
    INCLUDE_DIRS "${_MXR_INC_DIR}"
    LDFRAGMENTS "${_MXR_LDFRAG}"
    REQUIRES
        log
        newlib
        freertos
        esp8266
)

# ============================================================
#  2. Compatibility warning
# ============================================================
## ВНИМАНИЕ: имя архива libmxr_malloc.a зашито в ld/mxr_sections.lf.
## Если имя компонента/архива отличается (например mxr-malloc), маппинг
## .bss.mxriram → iram0_bss молча не применится, и состояние останется в DRAM.
## При переименовании компонента обновить archive в mxr_sections.lf.
# FIX(R4): предупреждение имеет смысл только если состояние лежит в IRAM bss
if(CONFIG_MXR_STATE_IN_IRAM)
    message(WARNING
        "MxR-malloc: archive name 'libmxr_malloc.a' is hardcoded in ld/mxr_sections.lf. "
        "If the component/library name differs, update archive in mxr_sections.lf "
        "or .bss.mxriram → iram0_bss mapping will silently not apply.")
endif()

if(CONFIG_MXR_WARN_HEAP_TRACING AND CONFIG_HEAP_TRACING AND CONFIG_MXR_INTEGRATION_WRAP)
    message(WARNING
        "MxR-malloc: CONFIG_HEAP_TRACING is enabled. "
        "Original heap tracing is not compatible with MxR wrap mode. "
        "Disable CONFIG_HEAP_TRACING or disable this warning."
    )
endif()

# ============================================================
#  3. Validate MXR_REGION_CONFIG at configure time (DRAM)
# ============================================================
string(STRIP "${CONFIG_MXR_REGION_CONFIG}" _MXR_CFG)
if(_MXR_CFG)
    # FIX(R5): пустые элементы и ';' пропускались CMake, но C-парсер их отвергает
    if(_MXR_CFG MATCHES ";" OR _MXR_CFG MATCHES "^," OR _MXR_CFG MATCHES ",$" OR
       _MXR_CFG MATCHES ",[ \t]*,")
        message(FATAL_ERROR
            "MxR-malloc: CONFIG_MXR_REGION_CONFIG='${CONFIG_MXR_REGION_CONFIG}' "
            "contains an empty entry or ';'. Use '<bytes>-<percent>%' entries "
            "separated by single commas.")
    endif()
    string(REPLACE "," ";" _MXR_ENTRIES "${_MXR_CFG}")
    list(LENGTH _MXR_ENTRIES _MXR_DRAM_COUNT)

    if(_MXR_DRAM_COUNT GREATER 32)
        message(FATAL_ERROR
            "MxR-malloc: Too many DRAM regions (${_MXR_DRAM_COUNT}). "
            "Maximum is 32.")
    endif()

    set(_MXR_PCT_SUM 0)
    set(_MXR_PREV_ALIGNED -1)
    set(_MXR_INDEX 0)

    foreach(_entry ${_MXR_ENTRIES})
        string(STRIP "${_entry}" _entry)

        # FIX(4.2): строгий формат <bytes>-<percent>%
        string(REGEX MATCH "^([0-9]+)-([0-9]+)%$" _MATCH "${_entry}")
        if(NOT _MATCH)
            message(FATAL_ERROR
                "MxR-malloc: Invalid DRAM region entry '${_entry}' in "
                "CONFIG_MXR_REGION_CONFIG='${CONFIG_MXR_REGION_CONFIG}'. "
                "Expected format: <bytes>-<percent>%")
        endif()

        set(_BOUNDARY ${CMAKE_MATCH_1})
        set(_PCT ${CMAKE_MATCH_2})
        # Normalize leading zeros so math(EXPR) matches decimal parsing in C.
        string(REGEX REPLACE "^0+([0-9]+)$" "\\1" _BOUNDARY "${_BOUNDARY}")
        string(REGEX REPLACE "^0+([0-9]+)$" "\\1" _PCT "${_PCT}")

        # FIX(4.2): percent 0..100 для каждой записи
        if(_PCT GREATER 100)
            message(FATAL_ERROR
                "MxR-malloc: DRAM region entry '${_entry}' has percent "
                "${_PCT} > 100")
        endif()
        # FIX: percent == 0 допустим только для последней записи
        math(EXPR _NEXT_INDEX "${_MXR_INDEX} + 1")
        if(_PCT EQUAL 0 AND _NEXT_INDEX LESS ${_MXR_DRAM_COUNT})
        message(FATAL_ERROR
        "MxR-malloc: DRAM region entry '${_entry}' (index ${_MXR_INDEX}) "
        "has percent 0 but is not the last entry. "
        "Only the last region may have percent 0.")
        endif()

        # Compact 16-bit fields store the aligned boundary. 65534/65535
        # align to 65536 and would wrap to zero. State-in-IRAM uses 32-bit
        # region fields, so the compact limit does not apply there.
        math(EXPR _ALIGNED "((${_BOUNDARY} + 3) / 4) * 4")
        if(_ALIGNED LESS 4)
            set(_ALIGNED 4)
        endif()
        if(CONFIG_MXR_COMPACT_TYPES AND NOT CONFIG_MXR_STATE_IN_IRAM AND _ALIGNED GREATER 65535)
            message(FATAL_ERROR
                "MxR-malloc: aligned DRAM region boundary ${_ALIGNED} exceeds 65535 "
                "while CONFIG_MXR_COMPACT_TYPES=y")
        endif()

        # Boundaries must strictly increase after 4-byte alignment.
        if(NOT _ALIGNED GREATER _MXR_PREV_ALIGNED)
            message(FATAL_ERROR
                "MxR-malloc: DRAM region boundaries must be strictly "
                "increasing after 4-byte alignment. Entry #${_MXR_INDEX} "
                "'${_entry}' aligns to ${_ALIGNED}, but previous aligned "
                "boundary is ${_MXR_PREV_ALIGNED}.")
        endif()
        set(_MXR_PREV_ALIGNED ${_ALIGNED})

        math(EXPR _MXR_PCT_SUM "${_MXR_PCT_SUM} + ${_PCT}")
        math(EXPR _MXR_INDEX "${_MXR_INDEX} + 1")
    endforeach()

    # первая граница должна быть <= 4 (MXR_ALIGN_SIZE)
    list(GET _MXR_ENTRIES 0 _MXR_FIRST_ENTRY)
    string(STRIP "${_MXR_FIRST_ENTRY}" _MXR_FIRST_ENTRY)
    if(_MXR_FIRST_ENTRY MATCHES "^([0-9]+)-")
        string(REGEX REPLACE "^0+([0-9]+)$" "\\1" _FIRST_BOUNDARY "${CMAKE_MATCH_1}")
        if(_FIRST_BOUNDARY GREATER 4)
            message(FATAL_ERROR
                "MxR-malloc: first DRAM region boundary is ${CMAKE_MATCH_1}, "
                "must be <= 4. Blocks smaller than ${CMAKE_MATCH_1} bytes "
                "would be unallocatable.")
        endif()
    endif()

    if(_MXR_PCT_SUM GREATER 100)
        message(FATAL_ERROR
            "MxR-malloc: DRAM region percent sum is ${_MXR_PCT_SUM}%, "
            "must be <= 100%")
    endif()

    # FIX(R6): если проценты всех, кроме последней записи, уже дают 100%,
    # последнему региону не остаётся памяти -> C-init откатывается на 1 регион.
    math(EXPR _MXR_NONLAST_SUM "${_MXR_PCT_SUM} - ${_PCT}")
    if(_MXR_DRAM_COUNT GREATER 1 AND NOT _MXR_NONLAST_SUM LESS 100)
        message(FATAL_ERROR
            "MxR-malloc: DRAM regions before the last one already take "
            "${_MXR_NONLAST_SUM}%; no memory is left for the last region.")
    endif()

    math(EXPR _MXR_REMAINING "100 - ${_MXR_PCT_SUM}")
    message(STATUS
             "MxR-malloc: DRAM region percent sum = ${_MXR_PCT_SUM}%"
             " (remaining ${_MXR_REMAINING}% goes to last region)")
    message(STATUS
        "MxR-malloc: ${_MXR_DRAM_COUNT} DRAM region(s) from "
        "'${CONFIG_MXR_REGION_CONFIG}'")
    target_compile_definitions(${COMPONENT_LIB} PUBLIC
        "MXR_PARSED_REGION_COUNT=${_MXR_DRAM_COUNT}")
else()
    message(STATUS
        "MxR-malloc: DRAM region config empty, using single flat region")
    target_compile_definitions(${COMPONENT_LIB} PUBLIC
        "MXR_PARSED_REGION_COUNT=1")
endif()

# ============================================================
#  3b. Validate MXR_IRAM_FALLBACK_REGION_CONFIG (IRAM fallback)
#  FIX(1.3): валидация только при включённом fallback
# ============================================================
if(CONFIG_MXR_USE_IRAM AND CONFIG_MXR_IRAM_FALLBACK_ENABLED)
    string(STRIP "${CONFIG_MXR_IRAM_FALLBACK_REGION_CONFIG}" _MXR_IRAM_CFG)
    if(_MXR_IRAM_CFG)
        # FIX(R5): см. DRAM
        if(_MXR_IRAM_CFG MATCHES ";" OR _MXR_IRAM_CFG MATCHES "^," OR
           _MXR_IRAM_CFG MATCHES ",$" OR _MXR_IRAM_CFG MATCHES ",[ \t]*,")
            message(FATAL_ERROR
                "MxR-malloc: CONFIG_MXR_IRAM_FALLBACK_REGION_CONFIG="
                "'${CONFIG_MXR_IRAM_FALLBACK_REGION_CONFIG}' contains an empty "
                "entry or ';'.")
        endif()
        string(REPLACE "," ";" _MXR_IRAM_ENTRIES "${_MXR_IRAM_CFG}")
        list(LENGTH _MXR_IRAM_ENTRIES _MXR_IRAM_COUNT)

        if(_MXR_IRAM_COUNT GREATER 32)
            message(FATAL_ERROR
                "MxR-malloc: Too many IRAM fallback regions "
                "(${_MXR_IRAM_COUNT}). Maximum is 32.")
        endif()

        set(_MXR_PCT_SUM 0)
        set(_MXR_PREV_ALIGNED -1)
        set(_MXR_INDEX 0)

        foreach(_entry ${_MXR_IRAM_ENTRIES})
            string(STRIP "${_entry}" _entry)

            # FIX(4.2): строгий формат
            string(REGEX MATCH "^([0-9]+)-([0-9]+)%$" _MATCH "${_entry}")
            if(NOT _MATCH)
                message(FATAL_ERROR
                    "MxR-malloc: Invalid IRAM fallback region entry "
                    "'${_entry}' in CONFIG_MXR_IRAM_FALLBACK_REGION_CONFIG="
                    "'${CONFIG_MXR_IRAM_FALLBACK_REGION_CONFIG}'. "
                    "Expected format: <bytes>-<percent>%")
            endif()

            set(_BOUNDARY ${CMAKE_MATCH_1})
            set(_PCT ${CMAKE_MATCH_2})
            string(REGEX REPLACE "^0+([0-9]+)$" "\\1" _BOUNDARY "${_BOUNDARY}")
            string(REGEX REPLACE "^0+([0-9]+)$" "\\1" _PCT "${_PCT}")

            # FIX(4.2): percent 0..100
            if(_PCT GREATER 100)
                message(FATAL_ERROR
                    "MxR-malloc: IRAM fallback region entry '${_entry}' "
                    "has percent ${_PCT} > 100")
            endif()
            # FIX: percent == 0 допустим только для последней записи
            math(EXPR _NEXT_INDEX "${_MXR_INDEX} + 1")
            if(_PCT EQUAL 0 AND _NEXT_INDEX LESS ${_MXR_IRAM_COUNT})
            message(FATAL_ERROR
            "MxR-malloc: IRAM fallback region entry '${_entry}' "
            "(index ${_MXR_INDEX}) has percent 0 but is not the last "
            "entry. Only the last region may have percent 0.")
            endif()

            # FIX(4.2): строго возрастающие границы после align4
            math(EXPR _ALIGNED "((${_BOUNDARY} + 3) / 4) * 4")
            if(_ALIGNED LESS 4)
                set(_ALIGNED 4)
            endif()
            if(CONFIG_MXR_COMPACT_TYPES AND NOT CONFIG_MXR_STATE_IN_IRAM AND _ALIGNED GREATER 65535)
                message(FATAL_ERROR
                    "MxR-malloc: aligned IRAM fallback region boundary ${_ALIGNED} exceeds 65535 "
                    "while CONFIG_MXR_COMPACT_TYPES=y")
            endif()
            if(NOT _ALIGNED GREATER _MXR_PREV_ALIGNED)
                message(FATAL_ERROR
                    "MxR-malloc: IRAM fallback region boundaries must be "
                    "strictly increasing after 4-byte alignment. Entry "
                    "#${_MXR_INDEX} '${_entry}' aligns to ${_ALIGNED}, but "
                    "previous aligned boundary is ${_MXR_PREV_ALIGNED}.")
            endif()
            set(_MXR_PREV_ALIGNED ${_ALIGNED})

            math(EXPR _MXR_PCT_SUM "${_MXR_PCT_SUM} + ${_PCT}")
            math(EXPR _MXR_INDEX "${_MXR_INDEX} + 1")
        endforeach()

        # первая граница <= 4
        list(GET _MXR_IRAM_ENTRIES 0 _MXR_IRAM_FIRST_ENTRY)
        string(STRIP "${_MXR_IRAM_FIRST_ENTRY}" _MXR_IRAM_FIRST_ENTRY)
        if(_MXR_IRAM_FIRST_ENTRY MATCHES "^([0-9]+)-")
            string(REGEX REPLACE "^0+([0-9]+)$" "\\1" _FIRST_IRAM_BOUNDARY "${CMAKE_MATCH_1}")
            if(_FIRST_IRAM_BOUNDARY GREATER 4)
                message(FATAL_ERROR
                    "MxR-malloc: first IRAM fallback region boundary is "
                    "${CMAKE_MATCH_1}, must be <= 4.")
            endif()
        endif()

        if(_MXR_PCT_SUM GREATER 100)
            message(FATAL_ERROR
                "MxR-malloc: IRAM region percent sum is ${_MXR_PCT_SUM}%, "
                "must be <= 100%")
        endif()

        # FIX(R6): см. DRAM
        math(EXPR _MXR_NONLAST_SUM "${_MXR_PCT_SUM} - ${_PCT}")
        if(_MXR_IRAM_COUNT GREATER 1 AND NOT _MXR_NONLAST_SUM LESS 100)
            message(FATAL_ERROR
                "MxR-malloc: IRAM fallback regions before the last one already "
                "take ${_MXR_NONLAST_SUM}%; no memory is left for the last region.")
        endif()

        math(EXPR _MXR_REMAINING "100 - ${_MXR_PCT_SUM}")
        message(STATUS
             "MxR-malloc: IRAM region percent sum = ${_MXR_PCT_SUM}%"
             " (remaining ${_MXR_REMAINING}% goes to last region)")
        message(STATUS
            "MxR-malloc: ${_MXR_IRAM_COUNT} IRAM fallback region(s) from "
            "'${CONFIG_MXR_IRAM_FALLBACK_REGION_CONFIG}'")
        target_compile_definitions(${COMPONENT_LIB} PUBLIC
            "MXR_IRAM_FB_PARSED_REGION_COUNT=${_MXR_IRAM_COUNT}")
    else()
        message(STATUS
            "MxR-malloc: IRAM fallback region config empty, using single "
            "flat region")
        target_compile_definitions(${COMPONENT_LIB} PUBLIC
            "MXR_IRAM_FB_PARSED_REGION_COUNT=1")
    endif()
endif()

# ============================================================
#  4. Linker wraps (ONLY applied in Wrap mode!)
# ============================================================
if(CONFIG_MXR_INTEGRATION_WRAP AND CONFIG_MXR_WRAP_LIBC AND
   CONFIG_MXR_USE_IRAM AND CONFIG_MXR_IRAM_FALLBACK_ENABLED AND
   NOT CONFIG_MXR_DEFAULT_DRAM_ONLY)
    message(WARNING
        "MxR-malloc: WRAP_LIBC + IRAM fallback + MXR_DEFAULT_DRAM_ONLY=n "
        "allows ordinary libc malloc() pointers to land in non-byte-addressable IRAM. "
        "This is unsafe unless every such allocation is accessed with 32-bit-only operations. "
        "Prefer CONFIG_MXR_DEFAULT_DRAM_ONLY=y.")
endif()

if(CONFIG_MXR_INTEGRATION_WRAP)
    set(MXR_WRAP_FLAGS
        "-Wl,--wrap=heap_caps_init"
        "-Wl,--wrap=_heap_caps_malloc"
        "-Wl,--wrap=_heap_caps_free"
        "-Wl,--wrap=_heap_caps_realloc"
        "-Wl,--wrap=_heap_caps_calloc"
        "-Wl,--wrap=_heap_caps_zalloc"
    )
    if(CONFIG_MXR_WRAP_HEAP_QUERY)
        list(APPEND MXR_WRAP_FLAGS
            "-Wl,--wrap=heap_caps_get_free_size"
            "-Wl,--wrap=heap_caps_get_minimum_free_size"
            "-Wl,--wrap=heap_caps_get_dram_free_size"
            "-Wl,--wrap=heap_caps_get_total_size"
            "-Wl,--wrap=heap_caps_get_allocated_size"
            "-Wl,--wrap=heap_caps_get_largest_free_block"
        )
    endif()
    if(CONFIG_MXR_WRAP_DEFAULT_POOL)
        list(APPEND MXR_WRAP_FLAGS
            "-Wl,--wrap=heap_caps_malloc_default"
            "-Wl,--wrap=heap_caps_realloc_default"
        )
    endif()
    if(CONFIG_MXR_WRAP_ESP_SYSTEM)
        list(APPEND MXR_WRAP_FLAGS
            "-Wl,--wrap=esp_get_free_heap_size"
            "-Wl,--wrap=esp_get_minimum_free_heap_size"
            "-Wl,--wrap=esp_get_free_internal_heap_size"
        )
    endif()
    if(CONFIG_MXR_WRAP_LIBC)
        list(APPEND MXR_WRAP_FLAGS
            "-Wl,--wrap=malloc"
            "-Wl,--wrap=free"
            "-Wl,--wrap=calloc"
            "-Wl,--wrap=realloc"
            "-Wl,--wrap=zalloc"
            "-Wl,--wrap=_malloc_r"
            "-Wl,--wrap=_free_r"
            "-Wl,--wrap=_calloc_r"
            "-Wl,--wrap=_realloc_r"
        )
    endif()
    target_link_libraries(${COMPONENT_LIB} INTERFACE ${MXR_WRAP_FLAGS})
endif()
if(CONFIG_MXR_INTEGRATION_PORT)
    message(WARNING
        "MxR-malloc: PORT mode defines malloc/free/calloc/realloc/zalloc "
        "directly. Ensure original newlib/libc implementations are excluded "
        "from the build, otherwise duplicate symbol errors will occur."
    )
endif()
if(CONFIG_MXR_INTEGRATION_COMPAT)
    message(WARNING "MxR-malloc: COMPAT defines heap_caps_* directly. Exclude the stock heap implementation to avoid duplicate symbols; WRAP is the recommended integration.")
endif()

