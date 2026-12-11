/*
 * This file is part of the Aaru Data Preservation Suite.
 * Copyright (c) 2019-2026 Natalia Portillo.
 *
 * This library is free software; you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License as
 * published by the Free Software Foundation; either version 2.1 of the
 * License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see <http://www.gnu.org/licenses/>.
 */

/**
 * @file test_main.cpp
 * @brief Entry point of the tests: every test runs in a working directory of its own.
 *
 * Tests create images with fixed names in their working directory. Run one after another, they reuse the names; run
 * in parallel (ctest -j), several processes would write the same file. Each test therefore runs in
 * work/<suite>.<test>, created under the directory the tests were started from, which keeps the data folder.
 */

#include <cstdio>
#include <string>

#if defined(_WIN32)
#include <direct.h>
#include <windows.h>
#define aaru_test_chdir _chdir
#define aaru_test_getcwd _getcwd
#define aaru_test_mkdir(path) _mkdir(path)
#define aaru_test_rmdir _rmdir
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#define aaru_test_chdir chdir
#define aaru_test_getcwd getcwd
#define aaru_test_mkdir(path) mkdir(path, 0755)
#define aaru_test_rmdir rmdir
#endif

#include "gtest/gtest.h"
#include "test_paths.h"

namespace
{
std::string start_directory;

/// Removes the files a test left in its directory (tests create no subdirectories), then the directory.
void RemoveDirectory(const std::string &directory)
{
#if defined(_WIN32)
    WIN32_FIND_DATAA entry;
    HANDLE           find = FindFirstFileA((directory + "\\*").c_str(), &entry);

    if(find != INVALID_HANDLE_VALUE)
    {
        do
            if(!(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                DeleteFileA((directory + "\\" + entry.cFileName).c_str());
        while(FindNextFileA(find, &entry));

        FindClose(find);
    }
#else
    DIR *dir = opendir(directory.c_str());

    if(dir != nullptr)
    {
        const struct dirent *entry;

        while((entry = readdir(dir)) != nullptr)
        {
            const std::string name = entry->d_name;
            if(name != "." && name != "..") unlink((directory + "/" + name).c_str());
        }

        closedir(dir);
    }
#endif

    aaru_test_rmdir(directory.c_str());
}

/// Moves every test to a working directory of its own, and back when it ends.
class WorkingDirectoryListener : public testing::EmptyTestEventListener
{
    std::string directory;

    void OnTestStart(const testing::TestInfo &info) override
    {
        std::string name = std::string(info.test_suite_name()) + "." + info.name();

        // Parameterized tests have slashes in their names
        for(char &c : name)
            if(c == '/' || c == '\\' || c == ':') c = '_';

        const std::string work = start_directory + "/work";
        directory              = work + "/" + name;

        aaru_test_mkdir(work.c_str());
        aaru_test_mkdir(directory.c_str());

        if(aaru_test_chdir(directory.c_str()) != 0) ADD_FAILURE() << "Cannot enter " << directory;
    }

    void OnTestEnd(const testing::TestInfo &info) override
    {
        aaru_test_chdir(start_directory.c_str());

        // A failed test keeps its files, to look at them
        if(info.result() == nullptr || !info.result()->Failed()) RemoveDirectory(directory);
    }
};
}  // namespace

char *aaru_test_data_dir(char *buffer, const size_t size)
{
    snprintf(buffer, size, "%s", start_directory.c_str());
    return buffer;
}

int main(int argc, char **argv)
{
    char directory[4096];

    if(aaru_test_getcwd(directory, sizeof(directory)) == nullptr)
    {
        fprintf(stderr, "Cannot get the working directory\n");
        return 1;
    }

    start_directory = directory;

    testing::InitGoogleTest(&argc, argv);
    testing::UnitTest::GetInstance()->listeners().Append(new WorkingDirectoryListener);

    return RUN_ALL_TESTS();
}
