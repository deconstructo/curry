# -DCURRY_TEST_CRASH_LOG=FILE: every test is started through crash_log.sh, which writes
# the test's name to FILE and forces it to the disk first. For finding the test that
# crashes the whole computer; off by default. Must come before the first add_test.
set(CURRY_TEST_CRASH_LOG "" CACHE FILEPATH "Record each test in this file, on disk, before it starts")
if(CURRY_TEST_CRASH_LOG)
    function(add_test)
        set(args "${ARGV}")
        list(GET args 1 name)
        list(FIND args COMMAND at)
        math(EXPR at "${at} + 1")
        list(GET args ${at} program)
        # CMake replaces a target's name by its path only in the first place.
        if(TARGET ${program})
            list(REMOVE_AT args ${at})
            list(INSERT args ${at} "$<TARGET_FILE:${program}>")
        endif()
        list(INSERT args ${at} "${CMAKE_CURRENT_SOURCE_DIR}/crash_log.sh"
             --log "${CURRY_TEST_CRASH_LOG}" run "${name}")
        _add_test(${args})
    endfunction()
endif()

add_executable(curry_test test_core.c)
target_link_libraries(curry_test PRIVATE curry_core)

add_test(NAME core           COMMAND curry_test)

# The segment layer of curry's own collector (src/gc/seg.c), built from its
# source: curry does not use it yet (own-collector-design-2026-12-26.md).
find_package(Threads REQUIRED)
add_executable(test_gc_seg test_gc_seg.c ${CMAKE_SOURCE_DIR}/src/gc/seg.c)
target_link_libraries(test_gc_seg PRIVATE Threads::Threads)
add_test(NAME gc_seg COMMAND test_gc_seg)
add_test(NAME json           COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/json_tests.scm)
add_test(NAME llm_json       COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/llm_json_tests.scm ${CMAKE_SOURCE_DIR}/lib/curry/modules/curry/llm.scm)
add_test(NAME sqlite         COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/sqlite_tests.scm)
add_test(NAME scheme_r7rs    COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/r7rs_tests.scm)
add_test(NAME gensym         COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/gensym_tests.scm)
add_test(NAME expander       COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/expander_tests.scm)
add_test(NAME gensym_scc     COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/gensym_scc_test.sh $<TARGET_FILE:curry>)
add_test(NAME cxxxr_accessors COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/cxxxr_accessor_tests.scm)
add_test(NAME scheme_r6rs    COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/r6rs_tests.scm)
add_test(NAME cond_expand    COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/cond_expand_tests.scm)
set_tests_properties(cond_expand PROPERTIES
    ENVIRONMENT "CURRY_MODULE_PATH=${CMAKE_CURRENT_SOURCE_DIR}/cond_expand_lib")
add_test(NAME srfi_s279_inspect COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_s279_inspect_tests.scm)
add_test(NAME include_relative COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/include_relative_tests.scm)
add_test(NAME define_library_stack_guard COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/define_library_stack_guard_tests.scm)
add_test(NAME module_isolation COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/module_isolation_tests.scm)
# (curry glsl) + (curry spacetime): emitter, CSE, CAS metric derivatives vs finite differences.
add_test(NAME spacetime COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/spacetime_tests.scm)
# (curry sym-scheme) + metric->procedure and the CPU geodesic integrator: the physics of spacetime_gpu in float64.
add_test(NAME spacetime_cpu COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/spacetime_cpu_tests.scm)
# examples/spacetime-horizon physics: closed-form Kerr-Schild slice vs the CAS metric,
# cone frames, and the falling observer's conserved quantities.
add_test(NAME spacetime_horizon COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/spacetime_horizon_tests.scm)
add_test(NAME vm_deep_recursion COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/vm_deep_recursion_tests.scm)
set_tests_properties(include_relative PROPERTIES
    ENVIRONMENT "CURRY_MODULE_PATH=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/include_relative")

# Both of these run the fixture's own main.scm directly as curry's
# positional script argument (not imported as a module) -- deliberately
# no WORKING_DIRECTORY override, so ctest's default cwd (the build
# directory) differs from the fixture's own directory, exercising the
# same cwd-independence these fixtures exist to check.
add_test(NAME load_dir_context_script_relative
    COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/load_dir_context/script_relative_load/main.scm)
add_test(NAME load_dir_context_exception_safety
    COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/load_dir_context/exception_safety/main.scm)
add_test(NAME load_dir_context_thread_safety
    COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/load_dir_context/thread_safety/main.scm)
add_test(NAME srfi_1 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_1_tests.scm)
add_test(NAME srfi_215 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_215_tests.scm)
add_test(NAME srfi_253 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_253_tests.scm)
add_test(NAME srfi_273 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_273_tests.scm)
add_test(NAME srfi_120 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_120_tests.scm)
add_test(NAME srfi_208 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_208_tests.scm)
add_test(NAME srfi_225 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_225_tests.scm)
add_test(NAME srfi_176 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_176_tests.scm)
add_test(NAME srfi_28 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_28_tests.scm)
add_test(NAME srfi_29 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_29_tests.scm)
add_test(NAME srfi_189 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_189_tests.scm)
add_test(NAME srfi_224 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_224_tests.scm)
add_test(NAME hash_tombstone COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/hash_tombstone_tests.scm)
# Before the lock (#454) a parallel map over bernoulli could hang, die on SIGFPE
# or return wrong values; a timeout makes a regression a fast failure.
add_test(NAME numtheory_cache_threads COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/numtheory_cache_threads_tests.scm)
set_tests_properties(numtheory_cache_threads PROPERTIES TIMEOUT 120)
# Before the locks (#452, #453) a parallel map writing one hash table never
# returned: a timeout turns a regression into a fast failure, not a hung CI job.
add_test(NAME shared_table_port COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/shared_table_port_tests.scm)
set_tests_properties(shared_table_port PROPERTIES TIMEOUT 120)
add_test(NAME string_case COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/string_case_tests.scm)
add_test(NAME string_fill COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/string_fill_tests.scm)
add_test(NAME string_append COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/string_append_tests.scm)
add_test(NAME string_ext_gc COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/string_ext_gc_tests.scm)
add_test(NAME string_threads COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/string_threads_tests.scm)
set_tests_properties(string_threads PROPERTIES TIMEOUT 120)
add_test(NAME guard_reraise COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/guard_reraise_tests.scm)
add_test(NAME after_thunk_unwind COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/after_thunk_unwind_tests.scm)
add_test(NAME c_form_escape COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/c_form_escape_tests.scm)
add_test(NAME c_form_escape_load COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/c_form_escape/main.scm)
add_test(NAME raise_continuable COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/raise_continuable_tests.scm)
add_test(NAME escape_restores COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/escape_restores_tests.scm)
add_test(NAME exception_model COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/exception_model_tests.scm)
add_test(NAME vm_overflow_unwind COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/vm_overflow_unwind_tests.scm)
add_test(NAME box_conversion COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/box_conversion_tests.scm)
add_test(NAME flat_closure_gaps COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/flat_closure_gaps_tests.scm)
add_test(NAME flat_closure_letrec COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/flat_closure_letrec_tests.scm)
add_test(NAME invalid_input COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/invalid_input_tests.scm)
add_test(NAME import_sets COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/import_sets_tests.scm)
add_test(NAME full_continuations COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/full_continuations_tests.scm)
add_test(NAME core_library COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/core_library_tests.scm)
add_test(NAME full_continuations_apply COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/full_continuations_apply_tests.scm)
add_test(NAME full_continuations_wind COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/full_continuations_wind_tests.scm)
add_test(NAME full_continuations_native COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/full_continuations_native_tests.scm)
add_test(NAME call_cc_full COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/call_cc_full_tests.scm)
add_test(NAME call_cc_share COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/call_cc_share_tests.scm)
add_test(NAME full_continuations_handlers
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/full_continuations_handlers_test.sh $<TARGET_FILE:curry>)
add_test(NAME macro_body_defines COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/macro_body_defines_tests.scm)
add_test(NAME case_lambda_core COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/case_lambda_core_tests.scm)
add_test(NAME akkadian_bindings COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/akkadian_bindings_tests.scm)
add_test(NAME library_template COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/library_template_tests.scm)
add_test(NAME akkadian_rename_onto_form COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/akkadian_rename_onto_form_tests.scm)
add_test(NAME form_macro_override COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/form_macro_override_tests.scm)
add_test(NAME keyword_shadowing COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/keyword_shadowing_tests.scm)
add_test(NAME global_form_shadowing COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/global_form_shadowing_tests.scm)
add_test(NAME global_shadowing_cache
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_global_shadowing_cache.sh
            $<TARGET_FILE:curry>)
add_test(NAME define_syntax_once
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_define_syntax_once.sh
            $<TARGET_FILE:curry>)
add_test(NAME constant_limit
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_constant_limit.sh
            $<TARGET_FILE:curry>)
add_test(NAME profiler COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/profiler_tests.scm)
add_test(NAME parameter_threads COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/parameter_threads_tests.scm)
set_tests_properties(parameter_threads PROPERTIES TIMEOUT 60)
add_test(NAME after_thunk_overflow
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/after_thunk_overflow_test.sh $<TARGET_FILE:curry>)
add_test(NAME compiler_gc COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/compiler_gc_tests.scm)
add_test(NAME let_star_malformed COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/let_star_malformed_tests.scm)
add_test(NAME nested_lambda_compile COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/nested_lambda_compile_tests.scm)
# RUN_SERIAL: it compares compile times, which other tests running distort (#592).
set_tests_properties(nested_lambda_compile PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
add_test(NAME symbolic_nc_cache COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/symbolic_nc_cache_tests.scm)
set_tests_properties(symbolic_nc_cache PROPERTIES TIMEOUT 60)   # #515: 18 s before the fix
add_test(NAME internal_names COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/internal_names_tests.scm)
add_test(NAME inline_capture COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/inline_capture_tests.scm)
add_test(NAME macro_scoping COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/macro_scoping_tests.scm)
add_test(NAME c_stack_audit COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/c_stack_audit_tests.scm)
add_test(NAME r7rs_gaps COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/r7rs_gaps_tests.scm)
add_test(NAME hash_equivalence COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/hash_equivalence_tests.scm)
add_test(NAME limit_complex_infinity COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/limit_complex_infinity_tests.scm)
add_test(NAME auto_diff_nested COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/auto_diff_nested_tests.scm)
add_test(NAME simplify_cancel COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/simplify_cancel_tests.scm)
add_test(NAME surreal_expt_exponent COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/surreal_expt_exponent_tests.scm)
add_test(NAME complex_expt_overflow COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/complex_expt_overflow_tests.scm)
add_test(NAME main_actor COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/main_actor_tests.scm)
add_test(NAME mpfr_complex_inverse COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/mpfr_complex_inverse_tests.scm)
add_test(NAME atan2_complex COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/atan2_complex_tests.scm)
add_test(NAME complex_sqrt_range COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/complex_sqrt_range_tests.scm)
add_test(NAME auto_diff_atan2 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/auto_diff_atan2_tests.scm)
add_test(NAME quad_infinite COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/quad_infinite_tests.scm)
add_test(NAME surreal_equal COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/surreal_equal_tests.scm)
add_test(NAME complex_expt COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/complex_expt_tests.scm)
add_test(NAME core_frame COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/core_frame_tests.scm)
add_test(NAME srfi_own_names COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_own_names_tests.scm)
add_test(NAME desugar_imports COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/desugar_imports_tests.scm)
add_test(NAME vm_batch_541 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/vm_batch_541_tests.scm)
add_test(NAME do_loop COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/do_loop_tests.scm)
# Source lines in error locations: the fixture fails on purpose, and the test
# passes when the error names line 5 (inside g) and line 9 (the call).
add_test(NAME source_lines COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/source_lines_fixture.scm)
set_tests_properties(source_lines PROPERTIES PASS_REGULAR_EXPRESSION
    "at g \\([^)]*source_lines_fixture\\.scm:5\\)[^\n]*\n[^\n]*source_lines_fixture\\.scm:9\\)")
add_test(NAME source_lines_qq COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/source_lines_qq_fixture.scm)
set_tests_properties(source_lines_qq PROPERTIES PASS_REGULAR_EXPRESSION
    "at <toplevel> \\([^)]*source_lines_qq_fixture\\.scm:9\\)")
# gc_init sets a 32 MB initial heap; GC_INITIAL_HEAP_SIZE wins. The second run
# checks that it still does (#645).
add_test(NAME gc_defaults COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/gc_defaults_tests.scm)
add_test(NAME gc_defaults_env COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/gc_defaults_tests.scm)
set_tests_properties(gc_defaults_env PROPERTIES ENVIRONMENT "GC_INITIAL_HEAP_SIZE=48M")
add_test(NAME gc_stop COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/gc_stop_tests.scm)
set_tests_properties(gc_stop PROPERTIES TIMEOUT 300)
add_test(NAME bignum_arith COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/bignum_arith_tests.scm)
add_test(NAME gc_large COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/gc_large_tests.scm)
set_tests_properties(gc_large PROPERTIES TIMEOUT 300)
add_test(NAME gc_large_cap COMMAND curry --clear-cache --gc-max-heap 128M ${CMAKE_CURRENT_SOURCE_DIR}/gc_large_cap_tests.scm)
set_tests_properties(gc_large_cap PROPERTIES TIMEOUT 300)
add_test(NAME gc_cap_peak COMMAND curry --clear-cache --gc-max-heap 128M ${CMAKE_CURRENT_SOURCE_DIR}/gc_cap_peak_tests.scm)
set_tests_properties(gc_cap_peak PROPERTIES TIMEOUT 300)
# Several runs: a stray word on the C stack sometimes keeps the vector (see the script).
add_test(NAME gc_dead_frame
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_gc_dead_frame.sh
            $<TARGET_FILE:curry> ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME circular_forms COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/circular_forms_tests.scm)
set_tests_properties(circular_forms PROPERTIES TIMEOUT 60)
add_test(NAME reader_batch_538 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/reader_batch_538_tests.scm)
add_test(NAME reader_batch_549 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/reader_batch_549_tests.scm)
add_test(NAME reader_writer_554 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/reader_writer_554_tests.scm)
add_test(NAME actor_closure COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/actor_closure_tests.scm)
add_test(NAME eval_contract COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/eval_contract_tests.scm)
add_test(NAME module_file COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/module_file_tests.scm)
set_tests_properties(module_file PROPERTIES ENVIRONMENT "CURRY_MODULE_PATH=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/module_file")
add_test(NAME continuation_expired COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/continuation_expired_tests.scm)
add_test(NAME c_stack_overflow COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/c_stack_overflow_tests.scm)
set_tests_properties(c_stack_overflow PROPERTIES TIMEOUT 120)
add_test(NAME list_traversal_arguments COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/list_traversal_arguments_tests.scm)
set_tests_properties(list_traversal_arguments PROPERTIES TIMEOUT 60)
add_test(NAME list_arguments COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/list_arguments_tests.scm)
add_test(NAME environment COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/environment_tests.scm)
add_test(NAME nan_bounds COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/nan_bounds_tests.scm)
# A loop that is not given a reachable bound would hang rather than fail.
set_tests_properties(nan_bounds PROPERTIES TIMEOUT 60)
add_test(NAME complex_compare COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/complex_compare_tests.scm)
add_test(NAME number_syntax_strict COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/number_syntax_strict_tests.scm)
add_test(NAME bignum_sign COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/bignum_sign_tests.scm)
add_test(NAME mpfr_inverse_domain COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/mpfr_inverse_domain_tests.scm)
add_test(NAME mpfr_exact COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/mpfr_exact_tests.scm)
add_test(NAME complex_inverse_huge COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/complex_inverse_huge_tests.scm)
add_test(NAME sx_limit_singular COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/sx_limit_singular_tests.scm)
add_test(NAME quaternion_edge COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/quaternion_edge_tests.scm)
add_test(NAME multi_component_real_zero COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/multi_component_real_zero_tests.scm)
add_test(NAME complex_inverse COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/complex_inverse_tests.scm)
add_test(NAME octonion_ops COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/octonion_ops_tests.scm)
add_test(NAME real_domain_complex COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/real_domain_complex_tests.scm)
add_test(NAME quotient_fixnum_min COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/quotient_fixnum_min_tests.scm)
add_test(NAME integer_flonum_division COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/integer_flonum_division_tests.scm)
add_test(NAME flonum_numerator COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/flonum_numerator_tests.scm)
add_test(NAME round_negative_half COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/round_negative_half_tests.scm)
add_test(NAME exact_flonum_compare COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/exact_flonum_compare_tests.scm)
add_test(NAME exactness_literals COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/exactness_literals_tests.scm)
add_test(NAME string_number_prefix COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/string_number_prefix_tests.scm)
add_test(NAME ratio_complex COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/ratio_complex_tests.scm)
add_test(NAME complex_exactness COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/complex_exactness_tests.scm)
add_test(NAME nan_compare COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/nan_compare_tests.scm)
add_test(NAME srfi_272 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_272_tests.scm)
add_test(NAME srfi_166 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_166_tests.scm)
add_test(NAME srfi_272_fancy COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_272_fancy_tests.scm)
add_test(NAME srfi_272_layout COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_272_layout_tests.scm)
add_test(NAME srfi_s26_cut COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_s26_cut_tests.scm)
add_test(NAME srfi_1_take_drop COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_1_take_drop_tests.scm)
add_test(NAME srfi_s14_char_sets COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_s14_char_sets_tests.scm)
add_test(NAME srfi_61_cond COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_61_cond_tests.scm)
add_test(NAME numeric_ext    COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/numeric_ext_tests.scm)
add_test(NAME symbolic      COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/symbolic_tests.scm)
# run_with_hang_dump.sh prints every thread's stack after 90 s (before the
# 120 s CTest TIMEOUT below), so a recurrence of the intermittent hang
# (issue #312) leaves a stack dump in the CI log.
add_test(NAME actors         COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run_with_hang_dump.sh 90
         $<TARGET_FILE:curry> --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/actors_tests.scm)
# Rare, non-deterministic hang observed once in CI (Ubuntu Debug, under
# ctest -j full-suite contention): the 2000-actor spawn/race regression
# test never returned, but did not reproduce in 9 follow-up attempts
# (isolated runs and full-suite loops alike). A hard timeout turns any
# future recurrence into a fast, diagnosable CTest TIMEOUT instead of a
# silent 15+ minute CI hang.
set_tests_properties(actors PROPERTIES TIMEOUT 120)
add_test(NAME dynamic_wind   COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/dynamic_wind_tests.scm)
add_test(NAME callcc_multivalue COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/callcc_multivalue_tests.scm)
add_test(NAME disassemble    COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/disassemble_tests.scm)
add_test(NAME inliner        COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/inliner_tests.scm)
add_test(NAME apply_tco      COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/apply_tco_tests.scm)
add_test(NAME global_cells COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/global_cells_tests.scm)
add_test(NAME shared_cells COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/shared_cells_tests.scm)
add_test(NAME open_code_binding COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/open_code_binding_tests.scm)
add_test(NAME r7rs_compliance COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/r7rs_compliance_tests.scm)
add_test(NAME tail_context COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/tail_context_tests.scm)
# about 14 s in a Debug build (1 100 000 iterations per case, past the frame limit)
set_tests_properties(tail_context PROPERTIES TIMEOUT 180)
add_test(NAME syntax_rules   COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/syntax_rules_tests.scm)
add_test(NAME syntax_rules_nested_ellipsis COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/syntax_rules_nested_ellipsis_tests.scm)
add_test(NAME syntax_case    COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/syntax_case_tests.scm)
add_test(NAME ode            COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/ode_tests.scm)
add_test(NAME pde_numerical COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/pde_numerical_tests.scm)
add_test(NAME d_operator    COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/d_operator_tests.scm)
add_test(NAME tuples        COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/tuple_tests.scm)
add_test(NAME tensor_layout COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/tensor_layout_tests.scm)
add_test(NAME partial       COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/partial_tests.scm)
add_test(NAME trig              COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/trig_tests.scm)
add_test(NAME transcendental   COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/transcendental_tests.scm)
add_test(NAME pde_symbolic     COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/pde_symbolic_tests.scm)
add_test(NAME sicm              COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/sicm_tests.scm)
add_test(NAME akkadian      COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/akkadian_tests.scm)
add_test(NAME bitwise       COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/bitwise_tests.scm)
add_test(NAME eval_environment COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/eval_environment_tests.scm)
add_test(NAME syntax_circular COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/syntax_circular_tests.scm)
add_test(NAME include COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/include_tests.scm)
add_test(NAME list_walk COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/list_walk_tests.scm)   # #892
set_tests_properties(list_walk PROPERTIES TIMEOUT 60)   # a circular list hung before #892
add_test(NAME port_direction COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/port_direction_tests.scm)   # #890
add_test(NAME port_parameters COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/port_parameters_tests.scm)
add_test(NAME reader_lists COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/reader_lists_tests.scm)
add_test(NAME member_assoc_compare COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/member_assoc_compare_tests.scm)
add_test(NAME sealed_environment COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/sealed_environment_tests.scm)
add_test(NAME reader_dotted_list COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/reader_dotted_list_tests.scm)
add_test(NAME add_mul_first_arg COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/add_mul_first_arg_tests.scm)
add_test(NAME jit_warm_type_errors COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/jit_warm_type_errors_tests.scm)
add_test(NAME complex_real_zero_sign COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/complex_real_zero_sign_tests.scm)
add_test(NAME definite_integral COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/definite_integral_tests.scm)
add_test(NAME fixnum_gcd_add COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/fixnum_gcd_add_tests.scm)
add_test(NAME conditions    COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/conditions_tests.scm)
add_test(NAME numtheory     COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/numtheory_tests.scm)
add_test(NAME sexagesimal   COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/sexagesimal_tests.scm)
add_test(NAME babylonian_astronomy COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/babylonian_astronomy_tests.scm)
add_test(NAME sx_rules      COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/sx_rules_tests.scm)
add_test(NAME sx_algebra    COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/sx_algebra_tests.scm)
add_test(NAME sx_poly       COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/sx_poly_tests.scm)
add_test(NAME sx_solve      COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/sx_solve_tests.scm)
add_test(NAME compound_unknown COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/compound_unknown_tests.scm)
set_tests_properties(compound_unknown PROPERTIES TIMEOUT 300)
add_test(NAME sx_risch      COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/sx_risch_tests.scm)
add_test(NAME logic        COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/logic_tests.scm)
add_test(NAME aviation_weather COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/aviation_weather_tests.scm)
add_test(NAME naips COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/naips_tests.scm)
add_test(NAME base64 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/base64_tests.scm)
add_test(NAME random       COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/random_tests.scm)
add_test(NAME gillespie    COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/gillespie_tests.scm)
add_test(NAME sets         COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/set_tests.scm)
add_test(NAME sets_module  COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/sets_module_tests.scm)
add_test(NAME oop          COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/oop_tests.scm)
add_test(NAME yaml         COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/yaml_tests.scm)
add_test(NAME binary_file  COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/binary_file_tests.scm)
add_test(NAME toml         COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/toml_tests.scm)
# #570: this test fails now and then on CI with "unbound variable: existing".
# The VM prints the failing chunk's bytecode when a global lookup fails (only
# shown by ctest for a failed test). Remove with the #570 diagnostics.
set_tests_properties(toml PROPERTIES ENVIRONMENT "CURRY_DEBUG_UNBOUND=1;CURRY_DEBUG_COMPILE_SYM=existing")
add_test(NAME matchable    COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/matchable_tests.scm)
add_test(NAME csv          COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/csv_tests.scm)
add_test(NAME schematic    COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/schematic_tests.scm)
add_test(NAME graphviz     COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/graphviz_tests.scm)
add_test(NAME xml          COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/xml_tests.scm)
add_test(NAME rss          COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/rss_tests.scm)
add_test(NAME atom         COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/atom_tests.scm)
add_test(NAME dot_locking  COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/dot_locking_tests.scm)
add_test(NAME zeromq       COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/zeromq_tests.scm)
add_test(NAME tts          COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/tts_tests.scm)
if(BUILD_FFI)
  # Tiny shared library used only by ffi_tests.scm's struct-by-value
  # ARGUMENT coverage. Standard libc has essentially no by-value
  # struct-argument functions to test against (div_t/ldiv_t cover
  # struct-by-value RETURN well via real libc; everything that takes a
  # struct takes it by pointer) -- this shim exists purely so that
  # direction has a genuine, independently-compiled C ABI to marshal
  # against too, not just curry's own code agreeing with itself. No
  # threading/blocking involved (unlike a some hypothetical pthread-based
  # fixture), so this is safe as permanent, deterministic CI coverage.
  add_library(ffi_struct_shim SHARED
    ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/ffi_struct_shim/shim.c)
  set_target_properties(ffi_struct_shim PROPERTIES PREFIX "")

  # (curry ffi) itself -- define-foreign fixed-arity and #:variadic paths,
  # against real libc functions (strlen/abs/snprintf) rather than a fake
  # library, since libc's ABI for these is stable across every platform
  # this runs on. No prior test file covered (curry ffi) directly at all.
  add_test(NAME ffi           COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/ffi_tests.scm)
  set_tests_properties(ffi PROPERTIES
    ENVIRONMENT "CURRY_TEST_FFI_STRUCT_SHIM=$<TARGET_FILE:ffi_struct_shim>")
  # (curry sql) unconditionally imports (curry mariadb)/(curry postgres),
  # both of which import (curry ffi) -- all three tests need BUILD_FFI=ON
  # to even import, regardless of whether a live MariaDB/PostgreSQL
  # server is reachable (mariadb_tests.scm/postgres_tests.scm test what's
  # possible without one -- see their own headers).
  add_test(NAME sql          COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/sql_tests.scm)
  add_test(NAME mariadb      COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/mariadb_tests.scm)
  add_test(NAME postgres     COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/postgres_tests.scm)
else()
  # #786: without the FFI, (curry ffi) imports and each foreign call says so
  add_test(NAME ffi_absent   COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/ffi_absent_tests.scm)
endif()
# #762: the C module API accessors check types and indexes. A small C module
# calls each accessor on whatever it is given, with no checks of its own.
add_library(apitest MODULE ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/api_accessors/apitest.c)
target_include_directories(apitest PRIVATE ${CMAKE_SOURCE_DIR}/include)
set_target_properties(apitest PROPERTIES PREFIX "" SUFFIX ".so"
  LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/fixture-mods)
if(APPLE)
  target_link_options(apitest PRIVATE -undefined dynamic_lookup)
endif()
add_test(NAME api_accessors COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/api_accessor_tests.scm)
set_tests_properties(api_accessors PROPERTIES
  ENVIRONMENT "CURRY_MODULE_PATH=${CMAKE_CURRENT_BINARY_DIR}/fixture-mods")
add_test(NAME hash_tables_srfi COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/hash_tables_srfi_tests.scm)
add_test(NAME timespec COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/timespec_tests.scm)
add_test(NAME srfi_receive_assume_optional COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_receive_assume_optional_tests.scm)
add_test(NAME srfi_comparators COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_comparators_tests.scm)
add_test(NAME srfi_hash_tables_125_126 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_hash_tables_125_126_tests.scm)
add_test(NAME srfi_sorting_vectors COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_sorting_vectors_tests.scm)
add_test(NAME srfi_sets_bags COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_sets_bags_tests.scm)
add_test(NAME srfi_generators COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_generators_tests.scm)
add_test(NAME srfi_threads COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_threads_tests.scm)
add_test(NAME srfi_misc COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_misc_tests.scm)
add_test(NAME srfi_numbered_shims COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_numbered_shims_tests.scm)
add_test(NAME srfi_numbered_shim_hash_family COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_numbered_shim_hash_family_tests.scm)
add_test(NAME srfi_numbered_shim_comparator_hash COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_numbered_shim_comparator_hash_tests.scm)
add_test(NAME srfi_srfi_prefixed_shims COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_srfi_prefixed_shims_tests.scm)
add_test(NAME srfi_s263_prototype_objects COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_s263_prototype_objects_tests.scm)
add_test(NAME srfi_s111_s195_boxes COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_s111_s195_boxes_tests.scm)
add_test(NAME srfi_s252_property_testing COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_s252_property_testing_tests.scm)
add_test(NAME srfi_s209_enums COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_s209_enums_tests.scm)
add_test(NAME srfi_s210_multiple_values COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_s210_multiple_values_tests.scm)
add_test(NAME srfi_s54_cat COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_s54_cat_tests.scm)
add_test(NAME srfi_9_31_45 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_9_31_45_tests.scm)
add_test(NAME case_lambda COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/case_lambda_tests.scm)
# Issue #604: these three still hang now and then, too rarely to reproduce.
# run_with_hang_dump.sh prints every thread's stack after 45 s (past the
# mock servers' 30 s accept timeout, before the CTest TIMEOUT below).
foreach(t websocket websocket_server ros)
    add_test(NAME ${t} COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run_with_hang_dump.sh 45
             $<TARGET_FILE:curry> --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/${t}_tests.scm)
endforeach()
# Issue #110: observed in CI (macos-latest, Release, under ctest -j
# full-suite contention, twice in a row on 2026-08-31) -- the "websocket"
# test hung completely silent for 28+ minutes until the whole job was
# cancelled, while "ros" (the same run) failed fast and cleanly with
# "tcp-listen: bind failed on port 17995". Root cause: these three tests
# each bound fixed, hardcoded port numbers, inherently vulnerable to
# collision under parallel CI load against another process (a lingering
# listener from a previous run, a system service, another test) already
# bound to the same port. Fixed at the root (not just papered over): all
# three now bind port 0 (an OS-assigned ephemeral port) and read back the
# actual port via socket-local-port/ws-listener-port
# (modules/network/srfi106.c, lib/curry/modules/curry/websocket.scm) --
# verified by holding all six of the OLD hardcoded ports busy from an
# external process and confirming all three suites still pass cleanly,
# since none of them depend on any fixed port anymore.
#
# The TIMEOUT below is kept anyway as defense-in-depth, matching the
# "actors" test's own identical treatment just above for its unrelated
# rare hang: even with the port-contention root cause closed, an
# open-ended hang from some OTHER cause is still better caught as a fast,
# diagnosable CTest TIMEOUT than a silent 28+ minute CI stall.
set_tests_properties(websocket websocket_server ros PROPERTIES TIMEOUT 90)
add_test(NAME srfi_95_78_212 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_95_78_212_tests.scm)
add_test(NAME srfi_141 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_141_tests.scm)
add_test(NAME srfi_151 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_151_tests.scm)
add_test(NAME srfi_41 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_41_tests.scm)
add_test(NAME mpfr COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/mpfr_tests.scm)
add_test(NAME cli
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_cli.sh
            $<TARGET_FILE:curry>)
# #589, #590, #591: where curry reads and writes files.
add_test(NAME cli_paths
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_cli_paths.sh
            $<TARGET_FILE:curry>)
# #518: a damaged or forged .scc is refused, never run.
add_test(NAME scc_hardening
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_scc_hardening.sh
            $<TARGET_FILE:curry>)
set_tests_properties(scc_hardening PROPERTIES TIMEOUT 300)
# #859: a script's cache misses when a library it imports, or a file it
# loads, has changed, or when the library's name resolves to another file.
add_test(NAME scc_dependencies
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_scc_dependencies.sh
            $<TARGET_FILE:curry>)
# Expander piece 4: a library file's own cache, replayed on the next load.
add_test(NAME scc_library_cache
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_scc_library_cache.sh
            $<TARGET_FILE:curry>)
add_test(NAME scc_syntax_cache
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_scc_syntax_cache.sh
            $<TARGET_FILE:curry>)
# Gap G1 (flat closures): the box pass keeps only code whose captured,
# assigned locals are all boxed (#862's programs included). Its second part
# uses a hook that exists only in Debug builds and is skipped in others.
add_test(NAME box_pass_mismatch
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_box_pass_mismatch.sh
            $<TARGET_FILE:curry> "${CMAKE_BUILD_TYPE}")
set_tests_properties(box_pass_mismatch PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77)
add_test(NAME address_space_limit
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_address_space_limit.sh $<TARGET_FILE:curry>)
set_tests_properties(address_space_limit PROPERTIES TIMEOUT 300)
# Issue #152's ,env regression subtest races two actors against a busy-wait
# poll loop (env152-loop) whose termination depends on both actors actually
# finishing -- the same open-ended-hang risk shape actors/websocket/ros
# already carry an explicit TIMEOUT for below, and for the same reason: a
# real hang here (e.g. a livelock in env.c's seqlock retry loop under
# sustained writer contention, see issue #153) would otherwise block only
# up to CI's 30-minute job-level timeout with no isolated, diagnosable
# ctest-level signal. cli normally completes in under 70s (observed up to
# ~70s in CI's own websocket-retry runs, ~25s locally); 300s gives
# generous headroom above that while still turning an open-ended hang into
# a fast, clearly-labeled TIMEOUT instead.
set_tests_properties(cli PROPERTIES TIMEOUT 300)
add_test(NAME debugger
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_debugger.sh
            $<TARGET_FILE:curry>)

# Module tests need the build-tree module directory on the search path
set(MOD_PATH "${CMAKE_BINARY_DIR}/mods")
set_tests_properties(akkadian PROPERTIES
    ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
set_tests_properties(numeric_ext actors ode pde_numerical d_operator tuples partial trig pde_symbolic sicm sexagesimal logic sets_module random gillespie oop yaml PROPERTIES
    ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")

if(BUILD_MODULE_GIT AND TARGET curry_git)
    add_test(NAME git COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/test_git.scm)
    set_tests_properties(git PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
endif()

# No dedicated suites existed for these five modules before issue #165's
# fix (unchecked handle-argument bytevector cast across most C modules) --
# each new file covers at least that regression; regex/sync also get full
# basic-correctness coverage since neither needs external
# network/server/credential state to exercise.
if(BUILD_MODULE_REGEX AND TARGET curry_regex)
    add_test(NAME regex COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/regex_tests.scm)
    set_tests_properties(regex PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
endif()

if(BUILD_MODULE_SYNC AND TARGET curry_sync)
    add_test(NAME sync COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/sync_tests.scm)
    set_tests_properties(sync PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
    add_test(NAME sync_with_mutex_continuations COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/sync_with_mutex_continuations_tests.scm)
    set_tests_properties(sync_with_mutex_continuations PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
    add_test(NAME sync_rwlock_once_barrier COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/sync_rwlock_once_barrier_tests.scm)
    set_tests_properties(sync_rwlock_once_barrier PROPERTIES TIMEOUT 120
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
    add_test(NAME sync_handles COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/sync_handle_tests.scm)
    set_tests_properties(sync_handles PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
endif()

if(BUILD_MODULE_FUTURE AND BUILD_MODULE_SYNC AND TARGET curry_future AND TARGET curry_sync)
    add_test(NAME future COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/future_tests.scm)
    set_tests_properties(future PROPERTIES TIMEOUT 120
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
endif()

if(BUILD_MODULE_STORAGE AND TARGET curry_storage)
    add_test(NAME storage COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/storage_tests.scm)
    set_tests_properties(storage PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
endif()

if(BUILD_MODULE_GRAPHQL AND TARGET curry_graphql)
    add_test(NAME graphql COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/graphql_tests.scm)
    set_tests_properties(graphql PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
endif()

if(BUILD_MODULE_NEO4J AND TARGET curry_neo4j)
    add_test(NAME neo4j COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/neo4j_tests.scm)
    set_tests_properties(neo4j PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
    if(TARGET curry_network)   # the stand-in server uses it
        add_test(NAME neo4j_replies COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/neo4j_replies_tests.scm)
        set_tests_properties(neo4j_replies PROPERTIES
            ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}" TIMEOUT 120)
    endif()
    # Needs a running server: skipped unless CURRY_NEO4J_PORT is set (see the file)
    add_test(NAME neo4j_live COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/neo4j_live_tests.scm)
    set_tests_properties(neo4j_live PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}" SKIP_RETURN_CODE 77 TIMEOUT 60)
endif()

# No dedicated suite existed for (curry image) before issue #167's fix
# (forged image vector causes an OOB heap read/write).
if(BUILD_MODULE_IMAGE AND TARGET curry_image)
    add_test(NAME image COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/image_tests.scm)
    set_tests_properties(image PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
endif()

if(TARGET curry_plplot)
    add_test(NAME plplot COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/test_plplot.scm)
    set_tests_properties(plplot PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
endif()

if(BUILD_MODULE_REDIS AND TARGET curry_redis AND TARGET curry_network)
    add_test(NAME redis_replies COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/redis_replies_tests.scm)
    set_tests_properties(redis_replies PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}" TIMEOUT 60)
endif()
if(BUILD_MODULE_REDIS AND TARGET curry_redis)
    add_test(NAME redis
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_redis.sh
                $<TARGET_FILE:curry>
                ${MOD_PATH})
endif()

if(BUILD_MODULE_MQTT AND TARGET curry_mqtt)
    add_test(NAME mqtt
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_mqtt.sh
                $<TARGET_FILE:curry>
                ${MOD_PATH})
endif()

if(BUILD_MODULE_MCP AND TARGET curry_mcp)
    add_test(NAME mcp
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_mcp.sh
                $<TARGET_FILE:curry>
                ${MOD_PATH})
endif()

if(BUILD_MODULE_LSP AND TARGET curry_lsp)
    add_test(NAME lsp
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_lsp.sh
                $<TARGET_FILE:curry>
                ${MOD_PATH})
endif()

# Jupyter kernel completion/inspect and rich result display over the real protocol. Needs the kernel
# (BUILD_JUPYTER_KERNEL) and a Python with jupyter_client: either set
# CURRY_JUPYTER_PYTHON, or it is taken from the `jupyter` launcher's shebang.
if(TARGET curry_jupyter)
    if(NOT CURRY_JUPYTER_PYTHON)
        find_program(CURRY_JUPYTER_LAUNCHER jupyter)
        if(CURRY_JUPYTER_LAUNCHER)
            file(STRINGS "${CURRY_JUPYTER_LAUNCHER}" _jl_first LIMIT_COUNT 1)
            string(REGEX REPLACE "^#!" "" _jl_py "${_jl_first}")
            execute_process(COMMAND ${_jl_py} -c "import jupyter_client"
                            RESULT_VARIABLE _jl_rc OUTPUT_QUIET ERROR_QUIET)
            if(_jl_rc EQUAL 0)
                set(CURRY_JUPYTER_PYTHON "${_jl_py}")
            endif()
        endif()
    endif()
    if(CURRY_JUPYTER_PYTHON)
        add_test(NAME jupyter_completion
            COMMAND ${CURRY_JUPYTER_PYTHON}
                    ${CMAKE_CURRENT_SOURCE_DIR}/test_jupyter_completion.py
                    $<TARGET_FILE:curry_jupyter>)
        add_test(NAME jupyter_display
            COMMAND ${CURRY_JUPYTER_PYTHON}
                    ${CMAKE_CURRENT_SOURCE_DIR}/test_jupyter_display.py
                    $<TARGET_FILE:curry_jupyter>)
    else()
        message(STATUS "jupyter_completion test skipped: no Python with jupyter_client (set CURRY_JUPYTER_PYTHON)")
    endif()
endif()

# The editor grammars and the LSP table list every global of a build with
# both the JIT and the FFI; only such a build can check them (#850).
if(BUILD_LLVM AND BUILD_FFI)
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME editor_syntax_current
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/gen-editor-syntax.py
                    --check --curry $<TARGET_FILE:curry>)
    endif()
endif()

if(BUILD_LLVM)
    add_test(NAME jit COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/jit_tests.scm)
    add_test(NAME jit_keyword_shadowing COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/jit_keyword_shadowing_tests.scm)
    add_test(NAME jit_malformed_forms COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/jit_malformed_forms_tests.scm)
    # The same suites again with CURRY_JIT=force: every closure the JIT
    # accepts is compiled on its first call, so the tests run as native
    # code instead of only the few functions that happen to get hot. A
    # failure here that the plain run does not have is a JIT bug. To run
    # the whole suite this way: CURRY_JIT=force ctest --test-dir build
    foreach(t r7rs r6rs syntax_rules syntax_case dynamic_wind numeric_ext
              actors add_mul_first_arg fixnum_gcd_add sexagesimal hash_tombstone string_case jit jit_bytecode
              continuation_expired escape_restores guard_reraise after_thunk_unwind exception_model eval_contract vm_overflow_unwind actor_closure box_conversion flat_closure_gaps flat_closure_letrec macro_body_defines keyword_shadowing internal_names macro_scoping vm_batch_541 do_loop jit_warm_type_errors invalid_input import_sets call_cc_full call_cc_share)
        add_test(NAME jit_force_${t}
                 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/${t}_tests.scm)
        set_tests_properties(jit_force_${t} PROPERTIES ENVIRONMENT "CURRY_JIT=force")
    endforeach()
    # The bytecode translator's own test file, plain and with every closure
    # compiled on its first call.
    add_test(NAME jit_bytecode COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/jit_bytecode_tests.scm)
    add_test(NAME jit_bytecode_exit COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/jit_bytecode_exit_tests.scm)
    set_tests_properties(jit_bytecode_exit PROPERTIES ENVIRONMENT "CURRY_JIT=force")
    # curry-jit-eval (a form compiled to bytecode and run, with the JIT on
    # every closure): these suites exercise it.
    foreach(t jit_keyword_shadowing global_form_shadowing)
        add_test(NAME jit_eval_force_${t}
                 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/${t}_tests.scm)
        set_tests_properties(jit_eval_force_${t} PROPERTIES ENVIRONMENT "CURRY_JIT=force")
    endforeach()
    add_test(NAME jit_perf_map
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/jit_perf_map_test.sh $<TARGET_FILE:curry>)
    set_tests_properties(jit_perf_map PROPERTIES ENVIRONMENT "CURRY_JIT=on")
    # #421: a loop that makes a call per iteration must not use C stack on
    # every iteration. The test compiles by hand with (jit-compile! f).
    add_test(NAME jit_loop_stack COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/jit_loop_stack_tests.scm)
    set_tests_properties(jit_loop_stack PROPERTIES TIMEOUT 120)
    add_test(NAME jit_force_loop_stack COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/jit_loop_stack_tests.scm)
    set_tests_properties(jit_force_loop_stack PROPERTIES TIMEOUT 120
                         ENVIRONMENT "CURRY_JIT=force")
    # CURRY_JIT=off must leave the JIT tests passing on the interpreter alone.
    add_test(NAME jit_off COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/jit_tests.scm)
    set_tests_properties(jit_off PROPERTIES ENVIRONMENT "CURRY_JIT=off")
endif()

if(BUILD_MODULE_NETWORK AND TARGET curry_network)
    add_test(NAME network COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/network_tests.scm)
    set_tests_properties(network PROPERTIES ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
    add_test(NAME srfi_106 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_106_tests.scm)
    set_tests_properties(srfi_106 PROPERTIES ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
    add_test(NAME char_ready COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/char_ready_tests.scm)
    set_tests_properties(char_ready PROPERTIES ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
endif()

# libpiper has no system package yet (see docs/reference/module-piper.md)
# and is OFF by default -- gated the same way BUILD_FFI-dependent suites
# below are, so this suite simply doesn't exist in ctest's list at all on
# an ordinary build, rather than being present and unconditionally
# failing to import.
if(BUILD_MODULE_PIPER AND TARGET curry_piper)
    add_test(NAME piper COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/piper_tests.scm)
    set_tests_properties(piper PROPERTIES ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
endif()

# No dedicated (curry crypto) suite existed before issue #161's fix --
# only akkadian_tests.scm's Akkadian-alias checks exercised it, and only
# incidentally.
if(BUILD_MODULE_CRYPTO AND TARGET curry_crypto)
    add_test(NAME crypto COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/crypto_tests.scm)
endif()

# (curry s3) imports (curry crypto) for HMAC-SHA256/SHA-256 and
# (curry http) for the actual requests -- both needed to even import,
# regardless of whether a live S3-compatible endpoint is reachable
# (s3_tests.scm's own live round-trip section skips cleanly unless
# CURRY_S3_TEST_ENDPOINT/BUCKET/ACCESS_KEY/SECRET_KEY are all set).
if(BUILD_MODULE_CRYPTO AND TARGET curry_crypto AND BUILD_MODULE_HTTP AND TARGET curry_http)
    add_test(NAME s3 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/s3_tests.scm)
    set_tests_properties(s3 PROPERTIES ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
endif()

# Issue #156: curl_global_init (libcurl, not thread-safe to call
# concurrently) was called unsynchronized from http.c/graphql.c/
# storage.c. graphql-client/swift-client/azure-client all reach the
# call directly in their constructor, no network access needed --
# http-request's own race needs a real request and skips cleanly if
# there's no network (see the test file's own header comment).
if(BUILD_MODULE_HTTP AND TARGET curry_http AND BUILD_MODULE_GRAPHQL AND TARGET curry_graphql AND BUILD_MODULE_STORAGE AND TARGET curry_storage)
    add_test(NAME curl_global_init_race COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/curl_global_init_race_tests.scm)
    set_tests_properties(curl_global_init_race PROPERTIES ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
endif()

# Pure-Scheme scientific I/O modules (fits/netcdf) plus the FFI-based hdf5
# wrapper (requires BUILD_FFI=ON to compile; libhdf5 itself is a
# runtime-only dlopen dependency, so hdf5_tests.scm skips cleanly if it's
# not installed rather than needing a build-time gate here).
add_test(NAME fits    COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/fits_tests.scm)
add_test(NAME netcdf  COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/netcdf_tests.scm)
if(BUILD_FFI)
    add_test(NAME hdf5 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/hdf5_tests.scm)
    # (curry ncurses) is the same pure-Scheme-+-FFI shape as hdf5 above:
    # requires BUILD_FFI=ON to compile, dlopens the system ncurses at
    # runtime. ncurses_tests.scm only checks import/constants — no
    # initscr()/newwin(), which need a real controlling terminal.
    add_test(NAME ncurses COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/ncurses_tests.scm)
    # (curry sdl3) dlopens the system SDL3 at runtime and skips cleanly when it
    # is missing. SDL_VIDEODRIVER=dummy runs it with no display and no window.
    add_test(NAME sdl3 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/sdl3_tests.scm)
    set_tests_properties(sdl3 PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
endif()

if(BUILD_MODULE_PROFILING AND TARGET curry_profiling)
    add_test(NAME profiling COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/profiling_tests.scm)
    set_tests_properties(profiling PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
    add_test(NAME sampler COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/sampler_tests.scm)
    set_tests_properties(sampler PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}"
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
endif()

if(BUILD_MODULE_POSIX AND TARGET curry_posix)
    add_test(NAME posix COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/posix_tests.scm)
    set_tests_properties(posix PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
    # (srfi s19 time) imports (curry posix) for current-time.
    add_test(NAME time_srfi COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/time_srfi_tests.scm)
    set_tests_properties(time_srfi PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
    add_test(NAME srfi_170 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_170_tests.scm)
    set_tests_properties(srfi_170 PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
    # Also needs (curry posix), transitively via (srfi srfi-170).
    add_test(NAME srfi_legacy_dashed_names COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_legacy_dashed_names_tests.scm)
    set_tests_properties(srfi_legacy_dashed_names PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
    # (curry okf) imports (curry posix) for directory walking and (srfi 19)
    # for staleness/log timestamps.
    add_test(NAME okf COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/okf_tests.scm)
    set_tests_properties(okf PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")

    # (curry airports) imports (curry posix) for create-directory/
    # rename-file/set-environment-variable! and (curry http) for the
    # cache-refresh download. airports_tests.scm redirects HOME to an
    # isolated fixture cache before importing the module, so it never
    # touches the network or the real user cache.
    if(BUILD_MODULE_HTTP AND TARGET curry_http)
        add_test(NAME airports COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/airports_tests.scm)
        set_tests_properties(airports PROPERTIES
            ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
    endif()
endif()

if(BUILD_MODULE_CODESETS AND TARGET curry_codesets)
    add_test(NAME codesets COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/codesets_tests.scm)
    set_tests_properties(codesets PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
endif()

# The board files of (curry rpi): Scheme only, so on every system.
file(GLOB rpi_boards RELATIVE ${CMAKE_SOURCE_DIR}/lib/curry/modules/curry/rpi-boards CONFIGURE_DEPENDS
     ${CMAKE_SOURCE_DIR}/lib/curry/modules/curry/rpi-boards/*.scm)
string(REPLACE ".scm" "" rpi_boards "${rpi_boards}")
string(REPLACE ";" ":" rpi_boards "${rpi_boards}")
add_test(NAME rpi_board COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/rpi_board_tests.scm)
set_tests_properties(rpi_board PROPERTIES ENVIRONMENT
    "CURRY_MODULE_PATH=${CMAKE_CURRENT_SOURCE_DIR}/rpi_board_lib;CURRY_RPI_TEST_BOARDS=1;CURRY_RPI_BOARDS=${rpi_boards}")

if(BUILD_MODULE_RPI AND TARGET curry_rpi)
    # rpi_tests.scm: hardware-free simulation tests + API surface check (Linux)
    add_test(NAME rpi COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/rpi_tests.scm)
    set_tests_properties(rpi PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH};CURRY_RPI_SOURCE=${CMAKE_SOURCE_DIR}/modules/rpi/rpi.c")
    # test_rpi.scm: smoke tests that open real device nodes (skipped if absent)
    add_test(NAME rpi_hw COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/test_rpi.scm)
    set_tests_properties(rpi_hw PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
endif()

add_test(NAME wrong_type COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/wrong_type_tests.scm)
if(BUILD_MODULE_JSON)
    add_test(NAME json_depth COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/json_depth_tests.scm)
    set_tests_properties(json_depth PROPERTIES ENVIRONMENT "CURRY_MODULE_PATH=${CMAKE_BINARY_DIR}/mods" TIMEOUT 120)
    add_test(NAME wrong_type_json COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/wrong_type_json_tests.scm)
    set_tests_properties(wrong_type_json PROPERTIES ENVIRONMENT "CURRY_MODULE_PATH=${CMAKE_BINARY_DIR}/mods")
    add_test(NAME json_strict COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/json_strict_tests.scm)
    set_tests_properties(json_strict PROPERTIES ENVIRONMENT "CURRY_MODULE_PATH=${CMAKE_BINARY_DIR}/mods" TIMEOUT 120)
endif()
add_test(NAME huge_results COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/huge_result_tests.scm)
add_test(NAME write_read_roundtrip COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/write_read_roundtrip_tests.scm)
add_test(NAME r7rs_missing_names COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/r7rs_missing_names_tests.scm)
add_test(NAME string_mutation_cache COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/string_mutation_cache_tests.scm)
set_tests_properties(string_mutation_cache PROPERTIES TIMEOUT 120)
add_test(NAME index_range COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/index_range_tests.scm)
add_test(NAME numeric_messages COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/numeric_messages_tests.scm)
if(BUILD_MODULE_TYPEDVEC AND TARGET curry_typedvec AND BUILD_MODULE_F64VECTOR AND TARGET curry_f64vector)
    # (srfi 4) imports both (curry typedvec) and (curry f64vector).
    add_test(NAME typedvec COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/typedvec_tests.scm)
    # TIMEOUT: list->Xvector of a circular list hung before #754.
    set_tests_properties(typedvec PROPERTIES TIMEOUT 60
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
    add_test(NAME index_range_typedvec COMMAND curry --clear-cache
             ${CMAKE_CURRENT_SOURCE_DIR}/index_range_typedvec_tests.scm)
    set_tests_properties(index_range_typedvec PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
    # (srfi 160) builds on (srfi 4) in pure Scheme -- same module dependency.
    add_test(NAME srfi_160 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/srfi_160_tests.scm)
    set_tests_properties(srfi_160 PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
endif()

# No dedicated suite existed for (curry vecdb) before issue #179's fix
# (unchecked vector/element casts on vecdb-add/vecdb-search's data args).
if(BUILD_MODULE_VECDB AND TARGET curry_vecdb)
    add_test(NAME vecdb COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/vecdb_tests.scm)
    set_tests_properties(vecdb PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
endif()

if(BUILD_MODULE_QT6 AND TARGET curry_qt6)
    # Phase 1 (widget creation) runs immediately; Phase 2 (painter / text
    # metrics) triggers an offscreen render via canvas-save-png!.
    # QT_QPA_PLATFORM=offscreen lets this run in CI without a display.
    add_test(NAME qt6 COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/test_qt6_new.scm)
    set_tests_properties(qt6 PROPERTIES
        ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH};QT_QPA_PLATFORM=offscreen"
        TIMEOUT 30)
    # gpu-* (QRhi) layer: real GPU work on a headless device. Prints SKIP
    # and passes when the host has no usable GPU backend.
    if(CURRY_QT6_GPU_BUILT)
        add_test(NAME qt6_gpu COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/gpu_tests.scm)
        set_tests_properties(qt6_gpu PROPERTIES
            ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH};QT_QPA_PLATFORM=offscreen"
            TIMEOUT 60)
        # Geodesics traced with GLSL generated from symbolic metrics, checked
        # against exact Schwarzschild deflection and Kerr capture limits.
        add_test(NAME spacetime_gpu COMMAND curry --clear-cache ${CMAKE_CURRENT_SOURCE_DIR}/spacetime_gpu_tests.scm)
        set_tests_properties(spacetime_gpu PROPERTIES
            ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH};QT_QPA_PLATFORM=offscreen"
            TIMEOUT 120)
    endif()
endif()
add_test(NAME tls_values    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/check_tls_values.sh ${CMAKE_SOURCE_DIR}/src)
add_test(NAME continuation_after_thunk_overflow
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/continuation_after_thunk_overflow_test.sh $<TARGET_FILE:curry>)
add_test(NAME actor_death_message
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/actor_death_message_test.sh $<TARGET_FILE:curry>)

# Handles of the C modules (#165, #828): forged and closed handles are refused.
set(HANDLE_MODS "")
foreach(m regex redis git sqlite graphql mqtt neo4j storage posix)
    string(TOUPPER ${m} M)
    if(BUILD_MODULE_${M} AND TARGET curry_${m})
        list(APPEND HANDLE_MODS ${m})
    endif()
endforeach()
if(HANDLE_MODS)
    add_test(NAME module_handles
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/module_handles_test.sh $<TARGET_FILE:curry> ${HANDLE_MODS})
    set_tests_properties(module_handles PROPERTIES ENVIRONMENT "CURRY_MODULE_PATH=${MOD_PATH}")
endif()

# The installed program: see install_check.cmake. Not with absolute folders, where it
# would replace a real install, nor when the installed curry gets no library path.
set(install_testable ${CMAKE_INSTALL_RPATH_USE_LINK_PATH})
if(CMAKE_SKIP_RPATH OR CMAKE_SKIP_INSTALL_RPATH)
  set(install_testable FALSE)
endif()
foreach(dir "${CMAKE_INSTALL_BINDIR}" "${CMAKE_INSTALL_LIBDIR}" "${CMAKE_INSTALL_INCLUDEDIR}" "${CMAKE_INSTALL_DOCDIR}")
  if(IS_ABSOLUTE "${dir}")
    set(install_testable FALSE)
  endif()
endforeach()
if(install_testable)
  add_test(NAME install COMMAND ${CMAKE_COMMAND}
      -DBUILD=${CMAKE_BINARY_DIR} -DBINDIR=${CMAKE_INSTALL_BINDIR} -DCONFIG=$<CONFIG>
      -DMODULE=$<$<TARGET_EXISTS:curry_json>:json>
      -P ${CMAKE_CURRENT_SOURCE_DIR}/install_check.cmake)
endif()

