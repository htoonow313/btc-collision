# Helper tool configuration

# Define source
set(HELPER_SOURCES
    main.cpp
)

add_executable(btc_helper ${HELPER_SOURCES})

# Include directories (access core library headers)
target_include_directories(btc_helper PRIVATE 
    ${CMAKE_SOURCE_DIR}/src
)

# Link against core library
target_link_libraries(btc_helper PRIVATE 
    btc_core
    CLI11::CLI11
    fmt::fmt
)

# Set properties
if(USE_CUDA)
    set_target_properties(btc_helper PROPERTIES CUDA_RESOLVE_DEVICE_SYMBOLS ON)
endif()