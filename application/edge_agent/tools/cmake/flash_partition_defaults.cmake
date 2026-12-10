# Deterministic partition-table selection for the selected board.
#
# The generated board_manager.defaults is the source of truth for the board
# flash size (and, when the board specifies one, the partition-table offset).
# This helper:
#
#   1. derives partitions_<flash>MB.csv from that board selection;
#   2. appends a generated sdkconfig defaults fragment so a fresh configure
#      selects the matching flash size and custom partition file;
#   3. migrates only the partition-selection keys in an existing sdkconfig
#      (all unrelated lines and line endings are preserved); and
#   4. exposes verification hooks for the effective sdkconfig and the built
#      partition-table binary.
#
# The migration/verification implementation lives in partition_defaults.py so
# the behavior is host-testable with cmake -P and Python.

if(NOT DEFINED EDGE_AGENT_PROJECT_LOG_PREFIX OR "${EDGE_AGENT_PROJECT_LOG_PREFIX}" STREQUAL "")
    set(EDGE_AGENT_PROJECT_LOG_PREFIX "[edge_agent]")
endif()

if(NOT DEFINED EDGE_AGENT_PARTITION_PROJECT_DIR OR "${EDGE_AGENT_PARTITION_PROJECT_DIR}" STREQUAL "")
    set(EDGE_AGENT_PARTITION_PROJECT_DIR "${CMAKE_SOURCE_DIR}")
endif()
if(NOT DEFINED EDGE_AGENT_PARTITION_BUILD_DIR OR "${EDGE_AGENT_PARTITION_BUILD_DIR}" STREQUAL "")
    set(EDGE_AGENT_PARTITION_BUILD_DIR "${CMAKE_BINARY_DIR}")
endif()

set(EDGE_AGENT_PARTITION_SCRIPT "${CMAKE_CURRENT_LIST_DIR}/partition_defaults.py")

if(NOT DEFINED EDGE_AGENT_PARTITION_BOARD_DEFAULTS OR "${EDGE_AGENT_PARTITION_BOARD_DEFAULTS}" STREQUAL "")
    set(EDGE_AGENT_PARTITION_BOARD_DEFAULTS
        "${EDGE_AGENT_PARTITION_PROJECT_DIR}/components/gen_bmgr_codes/board_manager.defaults")
endif()

if(SDKCONFIG)
    get_filename_component(EDGE_AGENT_PARTITION_SDKCONFIG "${SDKCONFIG}" ABSOLUTE
        BASE_DIR "${EDGE_AGENT_PARTITION_PROJECT_DIR}")
else()
    set(EDGE_AGENT_PARTITION_SDKCONFIG "${EDGE_AGENT_PARTITION_PROJECT_DIR}/sdkconfig")
endif()

if(NOT DEFINED EDGE_AGENT_PARTITION_PYTHON OR "${EDGE_AGENT_PARTITION_PYTHON}" STREQUAL "")
    find_program(EDGE_AGENT_PARTITION_PYTHON NAMES python3 python)
endif()
if(NOT EDGE_AGENT_PARTITION_PYTHON)
    message(FATAL_ERROR
        "${EDGE_AGENT_PROJECT_LOG_PREFIX} Python 3 is required to select and verify the "
        "partition table, but no python3/python executable was found.")
endif()
if(NOT EXISTS "${EDGE_AGENT_PARTITION_SCRIPT}")
    message(FATAL_ERROR
        "${EDGE_AGENT_PROJECT_LOG_PREFIX} Partition helper script not found: "
        "'${EDGE_AGENT_PARTITION_SCRIPT}'.")
endif()
execute_process(
    COMMAND "${EDGE_AGENT_PARTITION_PYTHON}" -c
            "import sys; raise SystemExit(0 if sys.version_info[0] == 3 else 1)"
    RESULT_VARIABLE _edge_agent_python_check)
if(NOT "${_edge_agent_python_check}" STREQUAL "0")
    message(FATAL_ERROR
        "${EDGE_AGENT_PROJECT_LOG_PREFIX} '${EDGE_AGENT_PARTITION_PYTHON}' is not Python 3; "
        "run from the ESP-IDF environment or set EDGE_AGENT_PARTITION_PYTHON to a Python 3 "
        "interpreter.")
endif()

if(NOT EXISTS "${EDGE_AGENT_PARTITION_BOARD_DEFAULTS}")
    message(FATAL_ERROR
        "${EDGE_AGENT_PROJECT_LOG_PREFIX} No generated board defaults at "
        "'${EDGE_AGENT_PARTITION_BOARD_DEFAULTS}'.\n"
        "Partition selection requires a selected board. Run:\n"
        "  idf.py bmgr -c ./boards -b <board>\n"
        "and configure/build again.")
endif()

# Read one unique line matching KEY=... from the generated board defaults.
function(edge_agent_partition_read_default regex description out_var)
    file(STRINGS "${EDGE_AGENT_PARTITION_BOARD_DEFAULTS}" _matches REGEX "${regex}")
    list(LENGTH _matches _count)
    if(_count GREATER 1)
        string(REPLACE ";" "\n  " _matches_text "${_matches}")
        message(FATAL_ERROR
            "${EDGE_AGENT_PROJECT_LOG_PREFIX} ${description} is ambiguous in "
            "'${EDGE_AGENT_PARTITION_BOARD_DEFAULTS}':\n  ${_matches_text}")
    elseif(_count EQUAL 1)
        list(GET _matches 0 _line)
        string(REGEX REPLACE "${regex}" "\\1" _value "${_line}")
        string(STRIP "${_value}" _value)
        set(${out_var} "${_value}" PARENT_SCOPE)
    else()
        set(${out_var} "" PARENT_SCOPE)
    endif()
endfunction()

edge_agent_partition_read_default(
    "^CONFIG_ESP_BOARD_NAME=\"([^\"]+)\"$" "Board name" EDGE_AGENT_PARTITION_BOARD_NAME)
if(NOT EDGE_AGENT_PARTITION_BOARD_NAME)
    set(EDGE_AGENT_PARTITION_BOARD_NAME "<unknown board>")
endif()

edge_agent_partition_read_default(
    "^CONFIG_ESPTOOLPY_FLASHSIZE_([0-9]+)MB=y$" "Flash size" EDGE_AGENT_PARTITION_FLASH_SIZE)
if(NOT EDGE_AGENT_PARTITION_FLASH_SIZE MATCHES "^(4|8|16|32)$")
    message(FATAL_ERROR
        "${EDGE_AGENT_PROJECT_LOG_PREFIX} Board '${EDGE_AGENT_PARTITION_BOARD_NAME}' does not "
        "select a supported flash size (4, 8, 16 or 32 MB) in "
        "'${EDGE_AGENT_PARTITION_BOARD_DEFAULTS}'. Found: "
        "'${EDGE_AGENT_PARTITION_FLASH_SIZE}'.")
endif()
set(EDGE_AGENT_PARTITION_FILENAME "partitions_${EDGE_AGENT_PARTITION_FLASH_SIZE}MB.csv")

# A board may also name the partition file explicitly. It must agree with the
# flash-size-derived name; silently choosing one over the other would recreate
# exactly the ambiguity this helper is meant to remove.
edge_agent_partition_read_default(
    "^CONFIG_PARTITION_TABLE_CUSTOM_FILENAME=\"([^\"]+)\"$" "Board partition filename"
    _edge_agent_board_partition_filename)
if(_edge_agent_board_partition_filename
   AND NOT _edge_agent_board_partition_filename STREQUAL "${EDGE_AGENT_PARTITION_FILENAME}")
    message(FATAL_ERROR
        "${EDGE_AGENT_PROJECT_LOG_PREFIX} Board '${EDGE_AGENT_PARTITION_BOARD_NAME}' selects "
        "${EDGE_AGENT_PARTITION_FLASH_SIZE} MB flash but names partition file "
        "'${_edge_agent_board_partition_filename}'; expected "
        "'${EDGE_AGENT_PARTITION_FILENAME}'.\n"
        "Fix the board defaults instead of silently selecting a different layout.")
endif()

edge_agent_partition_read_default(
    "^CONFIG_PARTITION_TABLE_OFFSET=(0x[0-9A-Fa-f]+)$" "Partition table offset"
    EDGE_AGENT_PARTITION_OFFSET)

set(EDGE_AGENT_PARTITION_CSV
    "${EDGE_AGENT_PARTITION_PROJECT_DIR}/${EDGE_AGENT_PARTITION_FILENAME}")
if(NOT EXISTS "${EDGE_AGENT_PARTITION_CSV}")
    message(FATAL_ERROR
        "${EDGE_AGENT_PROJECT_LOG_PREFIX} Expected partition file "
        "'${EDGE_AGENT_PARTITION_CSV}' for board '${EDGE_AGENT_PARTITION_BOARD_NAME}' "
        "(${EDGE_AGENT_PARTITION_FLASH_SIZE} MB) does not exist.")
endif()

# Migrate only the managed partition keys in an existing sdkconfig. Fresh
# configurations have no sdkconfig yet and are left untouched here.
if(EXISTS "${EDGE_AGENT_PARTITION_SDKCONFIG}")
    set(_edge_agent_migrate_args
        migrate
        --sdkconfig "${EDGE_AGENT_PARTITION_SDKCONFIG}"
        --flash-size-mb "${EDGE_AGENT_PARTITION_FLASH_SIZE}"
        --partition-filename "${EDGE_AGENT_PARTITION_FILENAME}")
    if(EDGE_AGENT_PARTITION_OFFSET)
        list(APPEND _edge_agent_migrate_args
            --partition-offset "${EDGE_AGENT_PARTITION_OFFSET}")
    endif()

    execute_process(
        COMMAND "${EDGE_AGENT_PARTITION_PYTHON}" "${EDGE_AGENT_PARTITION_SCRIPT}"
                ${_edge_agent_migrate_args}
        RESULT_VARIABLE _edge_agent_migrate_result
        OUTPUT_VARIABLE _edge_agent_migrate_output
        ERROR_VARIABLE _edge_agent_migrate_error)
    if(NOT "${_edge_agent_migrate_result}" STREQUAL "0")
        message(FATAL_ERROR
            "${EDGE_AGENT_PROJECT_LOG_PREFIX} Failed to reconcile stale partition settings in "
            "'${EDGE_AGENT_PARTITION_SDKCONFIG}' for board "
            "'${EDGE_AGENT_PARTITION_BOARD_NAME}' "
            "(${EDGE_AGENT_PARTITION_FLASH_SIZE} MB, ${EDGE_AGENT_PARTITION_FILENAME}).\n"
            "${_edge_agent_migrate_output}${_edge_agent_migrate_error}")
    endif()
    string(STRIP "${_edge_agent_migrate_output}" _edge_agent_migrate_output)
    if(_edge_agent_migrate_output)
        message(STATUS "${EDGE_AGENT_PROJECT_LOG_PREFIX} ${_edge_agent_migrate_output}")
    endif()
endif()

# The fragment is appended last so it wins over any earlier defaults entry.
set(EDGE_AGENT_PARTITION_DEFAULTS
    "${EDGE_AGENT_PARTITION_BUILD_DIR}/edge_agent_partition_auto.defaults")
file(MAKE_DIRECTORY "${EDGE_AGENT_PARTITION_BUILD_DIR}")
set(_edge_agent_fragment
    "# Auto-generated from the selected board flash size. Do not edit.\n# Board: ${EDGE_AGENT_PARTITION_BOARD_NAME} (${EDGE_AGENT_PARTITION_FLASH_SIZE} MB)\n")
foreach(_edge_agent_size 1 2 4 8 16 32 64 128)
    if(NOT _edge_agent_size STREQUAL "${EDGE_AGENT_PARTITION_FLASH_SIZE}")
        string(APPEND _edge_agent_fragment
            "# CONFIG_ESPTOOLPY_FLASHSIZE_${_edge_agent_size}MB is not set\n")
    endif()
endforeach()
string(APPEND _edge_agent_fragment
    "CONFIG_ESPTOOLPY_FLASHSIZE_${EDGE_AGENT_PARTITION_FLASH_SIZE}MB=y\n"
    "CONFIG_PARTITION_TABLE_CUSTOM=y\n"
    "CONFIG_PARTITION_TABLE_CUSTOM_FILENAME=\"${EDGE_AGENT_PARTITION_FILENAME}\"\n")
if(EDGE_AGENT_PARTITION_OFFSET)
    string(APPEND _edge_agent_fragment
        "CONFIG_PARTITION_TABLE_OFFSET=${EDGE_AGENT_PARTITION_OFFSET}\n")
endif()
file(WRITE "${EDGE_AGENT_PARTITION_DEFAULTS}" "${_edge_agent_fragment}")

if(SDKCONFIG_DEFAULTS)
    set(_edge_agent_defaults "${SDKCONFIG_DEFAULTS}")
elseif(NOT "$ENV{SDKCONFIG_DEFAULTS}" STREQUAL "")
    set(_edge_agent_defaults "$ENV{SDKCONFIG_DEFAULTS}")
else()
    set(_edge_agent_defaults "${EDGE_AGENT_PARTITION_PROJECT_DIR}/sdkconfig.defaults")
endif()
list(FIND _edge_agent_defaults "${EDGE_AGENT_PARTITION_DEFAULTS}" _edge_agent_fragment_index)
if(_edge_agent_fragment_index EQUAL -1)
    list(APPEND _edge_agent_defaults "${EDGE_AGENT_PARTITION_DEFAULTS}")
endif()
set(SDKCONFIG_DEFAULTS "${_edge_agent_defaults}")

message(STATUS
    "${EDGE_AGENT_PROJECT_LOG_PREFIX} Partition table auto-selected: "
    "${EDGE_AGENT_PARTITION_FILENAME} (board '${EDGE_AGENT_PARTITION_BOARD_NAME}', "
    "${EDGE_AGENT_PARTITION_FLASH_SIZE} MB)")

# Called by CMakeLists.txt after project() has generated the effective config.
function(edge_agent_verify_partition_defaults)
    if(NOT EXISTS "${EDGE_AGENT_PARTITION_SDKCONFIG}")
        message(FATAL_ERROR
            "${EDGE_AGENT_PROJECT_LOG_PREFIX} Effective sdkconfig "
            "'${EDGE_AGENT_PARTITION_SDKCONFIG}' was not generated.")
    endif()

    set(_edge_agent_verify_args
        verify
        --sdkconfig "${EDGE_AGENT_PARTITION_SDKCONFIG}"
        --flash-size-mb "${EDGE_AGENT_PARTITION_FLASH_SIZE}"
        --partition-filename "${EDGE_AGENT_PARTITION_FILENAME}"
        --partition-csv "${EDGE_AGENT_PARTITION_CSV}")
    if(EDGE_AGENT_PARTITION_OFFSET)
        list(APPEND _edge_agent_verify_args
            --partition-offset "${EDGE_AGENT_PARTITION_OFFSET}")
    endif()

    execute_process(
        COMMAND "${EDGE_AGENT_PARTITION_PYTHON}" "${EDGE_AGENT_PARTITION_SCRIPT}"
                ${_edge_agent_verify_args}
        RESULT_VARIABLE _edge_agent_verify_result
        OUTPUT_VARIABLE _edge_agent_verify_output
        ERROR_VARIABLE _edge_agent_verify_error)
    if(NOT "${_edge_agent_verify_result}" STREQUAL "0")
        message(FATAL_ERROR
            "${EDGE_AGENT_PROJECT_LOG_PREFIX} Effective partition configuration does not match "
            "selected board '${EDGE_AGENT_PARTITION_BOARD_NAME}' "
            "(${EDGE_AGENT_PARTITION_FLASH_SIZE} MB, ${EDGE_AGENT_PARTITION_FILENAME}).\n"
            "${_edge_agent_verify_output}${_edge_agent_verify_error}\n"
            "The build was stopped before packaging. Regenerate board defaults with "
            "'idf.py bmgr -c ./boards -b ${EDGE_AGENT_PARTITION_BOARD_NAME}' and remove "
            "'${EDGE_AGENT_PARTITION_SDKCONFIG}' if it is still stale.")
    endif()
    string(STRIP "${_edge_agent_verify_output}" _edge_agent_verify_output)
    if(_edge_agent_verify_output)
        message(STATUS "${EDGE_AGENT_PROJECT_LOG_PREFIX} ${_edge_agent_verify_output}")
    endif()
endfunction()

# Called by CMakeLists.txt after project(); verifies the built binary so an
# old/mismatched partition table cannot be packaged even if configure was
# skipped or a build artifact was reused.
function(edge_agent_add_partition_binary_check)
    if(TARGET partition_table_bin)
        set(_edge_agent_partition_dependency partition_table_bin)
    elseif(TARGET partition-table)
        set(_edge_agent_partition_dependency partition-table)
    else()
        message(WARNING
            "${EDGE_AGENT_PROJECT_LOG_PREFIX} Partition table build target not found; "
            "the generated partition binary will not be verified.")
        return()
    endif()

    set(_edge_agent_binary_verify_args
        verify
        --sdkconfig "${EDGE_AGENT_PARTITION_SDKCONFIG}"
        --flash-size-mb "${EDGE_AGENT_PARTITION_FLASH_SIZE}"
        --partition-filename "${EDGE_AGENT_PARTITION_FILENAME}"
        --partition-csv "${EDGE_AGENT_PARTITION_CSV}"
        --partition-bin
        "${EDGE_AGENT_PARTITION_BUILD_DIR}/partition_table/partition-table.bin")
    if(EDGE_AGENT_PARTITION_OFFSET)
        list(APPEND _edge_agent_binary_verify_args
            --partition-offset "${EDGE_AGENT_PARTITION_OFFSET}")
    endif()

    add_custom_target(edge_agent_verify_partition_defaults ALL
        COMMAND "${EDGE_AGENT_PARTITION_PYTHON}" "${EDGE_AGENT_PARTITION_SCRIPT}"
                ${_edge_agent_binary_verify_args}
        DEPENDS ${_edge_agent_partition_dependency}
        COMMENT "Verifying generated partition table against selected board"
        VERBATIM)
endfunction()
