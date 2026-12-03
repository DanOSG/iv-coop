#pragma once
namespace ivc::session_pause {
// CE-only, guarded call-site hooks: keep normal frontend menu access but select
// its multiplayer timer path while our own network session exists.
bool install();
void set_active(bool active);
} // namespace ivc::session_pause
