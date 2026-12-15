#pragma once

#include "clinic/network_monitor.h"

#include <string>
#include <vector>

namespace clinic {

bool CollectProcessNetworkActivity(
    std::vector<ProcessNetworkActivity>& activities,
    bool includeCommandLine,
    std::wstring& error);

} // namespace clinic
