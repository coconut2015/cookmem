/*
 * Copyright (c) 2026 Heng Yuan
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
// Many Windows headers, such as strsafe.h, define WINAPI_FAMILY for desktop
// programs without including windows.h.  cookmem.h must not include windows.h
// because of that.
#include <strsafe.h>

#if !defined(WINAPI_FAMILY) || defined(_WINDOWS_)
#error "This test needs a header that sets WINAPI_FAMILY without windows.h."
#endif

#include <cookmem.h>

#ifdef _WINDOWS_
#error "cookmem.h must not include windows.h in a desktop program."
#endif

#include "test_include.cpp"
