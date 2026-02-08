# 收集测试源文件
set(TEST_SOURCES
    # test_main.cpp
    # test_crypto.cpp
    # test_oss.cpp
    # test_state_engine.cpp
    # test_state_sync_refine.cpp
    # test_pipeline.cpp
    # test_kernel_filter.cpp
    # test_pipeline_integration.cpp
    # test_address_loader.cpp
    # test_result_recovery.cpp
    # test_entropy_mix.cpp
    # test_etl_parser.cpp
    # test_bip_derivation.cpp
    # test_hd_consistency.cpp
    test_hd_performance.cpp
    test_phase1_crypto_common.cpp
    test_phase2_bip.cpp
    test_phase3_data_etl.cpp
    test_phase4_state.cpp
    test_phase5_kernel_pipeline.cpp
    test_phase6_notify_config.cpp
)

add_executable(unit_tests ${TEST_SOURCES})

# 链接 GTest 和 核心库
target_link_libraries(unit_tests PRIVATE GTest::gtest_main GTest::gmock btc_core)

# 添加测试发现功能
include(GoogleTest)
gtest_discover_tests(unit_tests)

# 注册脚本测试
#add_test(NAME Integration_DryRun COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/integration_test.sh)