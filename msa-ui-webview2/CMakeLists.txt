set(WEBVIEW2_VERSION 1.0.664.37)
set(WEBVIEW2_DIR ${CMAKE_BINARY_DIR}/webview2)
if(NOT EXISTS ${WEBVIEW2_DIR}/build/native/include/WebView2.h)
    file(DOWNLOAD https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/${WEBVIEW2_VERSION}
        ${CMAKE_BINARY_DIR}/webview2.zip STATUS webview2_status)
    list(GET webview2_status 0 webview2_code)
    if(NOT webview2_code EQUAL 0)
        message(FATAL_ERROR "Failed to download WebView2 SDK: ${webview2_status}")
    endif()
    file(ARCHIVE_EXTRACT INPUT ${CMAKE_BINARY_DIR}/webview2.zip DESTINATION ${WEBVIEW2_DIR})
endif()

add_executable(msa-ui-qt WIN32 main.cpp)
target_include_directories(msa-ui-qt PRIVATE ${WEBVIEW2_DIR}/build/native/include)
target_link_libraries(msa-ui-qt daemon-server-utils simpleipc nlohmann_json ole32 user32 uuid)
add_custom_command(TARGET msa-ui-qt POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${WEBVIEW2_DIR}/build/native/x64/WebView2Loader.dll $<TARGET_FILE_DIR:msa-ui-qt>)
