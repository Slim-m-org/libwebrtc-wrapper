// Copyright 2026 libwebrtc project authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#include "src/win/display_monitors.h"

#include <iostream>
#include <optional>
#include <string>
#include <vector>

#include "test/gtest.h"

namespace {

using libwebrtc_capture::ActiveMonitor;
using libwebrtc_capture::DisplayMonitors;

std::string Ascii(const std::wstring& text) {
  std::string result;
  for (wchar_t c : text) {
    result += c < 128 ? static_cast<char>(c) : '?';
  }
  return result;
}

// Asks the Windows it runs on, which may have no monitor or not tell of it.
TEST(SameMonitorListTest, RealListsAgree) {
  const DisplayMonitors monitors;
  const std::optional<std::vector<ActiveMonitor>> active = monitors.Active();
  int with_ids = 0;
  for (int i = 0; !monitors.NameOf(i).empty(); ++i) {
    const std::wstring name = monitors.NameOf(i);
    EXPECT_EQ(monitors.IndexOf(name), i) << Ascii(name);
    EXPECT_EQ(monitors.StateOf(name), monitors.StateOf(name)) << Ascii(name);
    std::cout << Ascii(name) << "\n";
    for (const std::wstring& id : monitors.DeviceIdsOf(name)) {
      std::cout << "  id " << Ascii(id) << "\n";
      ++with_ids;
    }
  }
  std::cout << monitors.ScreenNames().size() << " screens, paths "
            << (active ? "readable" : "unreadable") << "\n";
  if (monitors.ScreenNames().empty()) {
    EXPECT_EQ(with_ids, 0);
  }
  if (active) {
    for (const ActiveMonitor& monitor : *active) {
      std::cout << "  " << Ascii(monitor.gdi_name) << " path "
                << Ascii(monitor.path) << "\n";
      EXPECT_TRUE(monitors.IndexOf(monitor.gdi_name).has_value())
          << Ascii(monitor.gdi_name);
      EXPECT_FALSE(monitors.StateOf(monitor.gdi_name).empty())
          << Ascii(monitor.gdi_name);
    }
  }
}

}  // namespace
