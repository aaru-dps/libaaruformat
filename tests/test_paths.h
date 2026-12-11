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
 * @file test_paths.h
 * @brief Where the tests find their data.
 *
 * Every test runs in a working directory of its own (see test_main.cpp), so the images it creates never collide with
 * those of a test running at the same time. Test data stays in the data folder of the directory the tests were
 * started from, which this returns.
 */

#ifndef LIBAARUFORMAT_TESTS_TEST_PATHS_H
#define LIBAARUFORMAT_TESTS_TEST_PATHS_H

#include <cstddef>

/// Copies to buffer the directory the tests were started from, which holds the data folder. Returns buffer.
char *aaru_test_data_dir(char *buffer, size_t size);

#endif  // LIBAARUFORMAT_TESTS_TEST_PATHS_H
