#pragma once

#include <string>

namespace clinic {

bool EncryptConfigSecret(const std::wstring& plaintext,
                         std::wstring& encrypted,
                         std::wstring& error);
bool DecryptConfigSecret(const std::wstring& value,
                         std::wstring& plaintext,
                         std::wstring& error);

} // namespace clinic
