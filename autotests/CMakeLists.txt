# SPDX-FileCopyrightText: 2026 erastmorgan
# SPDX-License-Identifier: BSD-2-Clause

find_package(Qt6 ${QT_MIN_VERSION} CONFIG REQUIRED Test DBus)

# The helpers under test are header-only; linking KRdp only pulls in its
# include directories (FreeRDP, Qt) and keeps the tests in sync with the
# library build flags.
ecm_add_tests(
    inputfilterstest.cpp
    videostreamhelperstest.cpp
    LINK_LIBRARIES Qt::Test KRdp
)

foreach(test inputfilterstest videostreamhelperstest)
    target_include_directories(${test} PRIVATE ${CMAKE_SOURCE_DIR}/src)
endforeach()

# PortalRequest is not exported from KRdp, so compile it into the test.
ecm_add_test(
    portalrequesttest.cpp
    ${CMAKE_SOURCE_DIR}/src/PortalRequest.cpp
    TEST_NAME portalrequesttest
    LINK_LIBRARIES Qt::Test Qt::DBus
)
target_include_directories(portalrequesttest PRIVATE ${CMAKE_SOURCE_DIR}/src)
