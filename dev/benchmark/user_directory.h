#pragma once

namespace sap_benchmark
{
// Only the explicitly staged private run requests this redirection.
// A false result must abort that launch before returning to the game.
bool PrepareUserDirectory() noexcept;
bool UserDirectoryRedirected() noexcept;
}
