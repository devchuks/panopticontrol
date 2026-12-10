#include "core/store_app.h"

#include <gtest/gtest.h>

using pc::in_store_app_folder;

TEST(StoreApp, OnlyTheProtectedFolders) {
    EXPECT_TRUE(in_store_app_folder(R"(C:\Program Files\WindowsApps\Example.App_1.0_x64__abc\App.exe)"));
    EXPECT_TRUE(in_store_app_folder(R"(c:\PROGRAM FILES\windowsapps\Example\App.exe)"));
    EXPECT_TRUE(in_store_app_folder(R"(D:\WindowsApps\Example\App.exe)"));  // apps moved to another drive
    EXPECT_FALSE(in_store_app_folder(R"(C:\Users\me\Downloads\WindowsApps\App.exe)"));
    EXPECT_FALSE(in_store_app_folder(R"(C:\Program Files\WindowsAppsX\App.exe)"));
    EXPECT_FALSE(in_store_app_folder(R"(C:\Program Files\WindowsApps\)"));  // the folder itself
    EXPECT_FALSE(in_store_app_folder(R"(\\server\WindowsApps\App.exe)"));
    EXPECT_FALSE(in_store_app_folder(""));
}
