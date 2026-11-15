gtest_dep = dependency('gtest', main: true, disabler: true, required: false)
gmock_dep = dependency('gmock', disabler: true, required: false)
if not gtest_dep.found() or not gmock_dep.found()
    gtest_proj = import('cmake').subproject('googletest', required: false)
    if gtest_proj.found()
        gtest_dep = declare_dependency(
            dependencies: [
                dependency('threads'),
                gtest_proj.dependency('gtest'),
                gtest_proj.dependency('gtest_main'),
            ],
        )
        gmock_dep = gtest_proj.dependency('gmock')
    else
        assert(
            not get_option('tests').allowed(),
            'Googletest is required if tests are enabled',
        )
    endif
endif

tests = {
    'dump_metadata_test': ['../dump_metadata.cpp', 'fsync_fault.cpp'],
    'dump_create_params_test': [],
    'watch_events_test': ['../watch.cpp'],
    'core_dump_retry_test': ['../core_dump_retry.cpp'],
    'debug_inif_test': ['../dump_serialize.cpp'],
}

foreach t, sources : tests
    test(
        t,
        executable(
            t.underscorify(),
            t + '.cpp',
            sources,
            link_args: t == 'dump_metadata_test' ? ['-Wl,--wrap=fsync'] : [],
            include_directories: ['.', '../'],
            implicit_include_directories: false,
            dependencies: [
                gtest_dep,
                gmock_dep,
                phosphor_dbus_interfaces_dep,
                phosphor_logging_dep,
                cereal_dep,
                sdeventplus_dep,
                libsystemd,
                nlohmann_json_dep,
            ],
        ),
        workdir: meson.current_source_dir(),
    )
endforeach

test('dreport', python, args: files('dreport_test.py'))
test('map_gen', python, args: files('map_gen_test.py'))
if get_option('openpower-dumps-extension').allowed()
    entry_test = executable(
        'op_entry_test',
        'op_entry_test.cpp',
        'fsync_fault.cpp',
        '../dump_entry.cpp',
        '../dump_actions.cpp',
        '../dump_manager.cpp',
        '../dump_metadata.cpp',
        '../dump_offload.cpp',
        '../dump_utils.cpp',
        '../watch.cpp',
        '../dump-extensions/openpower-dumps/op_dump_util.cpp',
        '../dump-extensions/openpower-dumps/op_dump_admission.cpp',
        '../dump-extensions/openpower-dumps/dump_entry_factory.cpp',
        '../dump-extensions/openpower-dumps/dump_manager_openpower.cpp',
        '../dump-extensions/openpower-dumps/openpower_dump_entry.cpp',
        '../dump-extensions/openpower-dumps/entry_storage.cpp',
        '../dump-extensions/openpower-dumps/entry_files.cpp',
        dump_types_hpp,
        dump_types_cpp,
        link_args: ['-Wl,--wrap=fsync'],
        include_directories: ['.', '../'],
        dependencies: [
            gtest_dep,
            gmock_dep,
            sdbusplus_dep,
            sdeventplus_dep,
            phosphor_dbus_interfaces_dep,
            phosphor_logging_dep,
            nlohmann_json_dep,
            libsystemd,
        ],
    )
    test('op_entry_test', find_program('run-private-bus.sh'), args: [entry_test])
endif

if get_option('openpower-dumps-extension').allowed()
    admission_test = executable(
        'op_dump_admission_test',
        'op_dump_admission_test.cpp',
        '../dump-extensions/openpower-dumps/op_dump_admission.cpp',
        include_directories: ['.', '../'],
        dependencies: [
            gtest_dep,
            sdbusplus_dep,
            phosphor_dbus_interfaces_dep,
            phosphor_logging_dep,
            libsystemd,
        ],
    )
    test(
        'op_dump_admission_test',
        find_program('run-private-bus.sh'),
        args: [admission_test],
        timeout: 15,
    )
endif

# Exercise the production BMC event consumer, not only the inotify decoder.
bmc_watch_test = executable(
    'bmc_watch_test',
    'bmc_watch_test.cpp',
    '../dump_manager_bmc.cpp',
    '../bmc_dump_entry.cpp',
    '../dump_entry.cpp',
    '../dump_actions.cpp',
    '../dump_metadata.cpp',
    '../dump_manager.cpp',
    '../dump_offload.cpp',
    '../dump_utils.cpp',
    '../watch.cpp',
    dump_types_hpp,
    dump_types_cpp,
    include_directories: ['.', '../'],
    dependencies: [
        gtest_dep,
        sdbusplus_dep,
        sdeventplus_dep,
        phosphor_dbus_interfaces_dep,
        phosphor_logging_dep,
        nlohmann_json_dep,
        libsystemd,
    ],
)
test(
    'bmc_watch_test',
    find_program('run-private-bus.sh'),
    args: [bmc_watch_test],
)

bmc_recovery_test = executable(
    'bmc_entry_test',
    'bmc_entry_test.cpp',
    'fsync_fault.cpp',
    '../dump_entry.cpp',
    '../bmc_dump_entry.cpp',
    '../dump_actions.cpp',
    '../dump_manager.cpp',
    '../dump_metadata.cpp',
    '../dump_offload.cpp',
    '../dump_utils.cpp',
    dump_types_hpp,
    dump_types_cpp,
    link_args: ['-Wl,--wrap=fsync'],
    include_directories: ['.', '../'],
    dependencies: [
        gtest_dep,
        sdbusplus_dep,
        sdeventplus_dep,
        phosphor_dbus_interfaces_dep,
        phosphor_logging_dep,
        nlohmann_json_dep,
        libsystemd,
    ],
)
test(
    'bmc_entry_test',
    find_program('run-private-bus.sh'),
    args: [bmc_recovery_test],
)
