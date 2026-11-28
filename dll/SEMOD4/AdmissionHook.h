#pragma once
#include <string>
#include <vector>
namespace semod::admission {
bool Install(std::string* error=nullptr) noexcept;
void Shutdown() noexcept;
void Publish(const std::vector<std::string>& blocked,bool locked,int limit,bool autoBlacklist);
std::vector<std::string> PendingAutoBans();
void AcknowledgeAutoBan(const std::string& id);
bool Ready() noexcept;
std::string CurrentHostSteamId() noexcept;
} // namespace semod::admission
