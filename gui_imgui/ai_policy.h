#pragma once

namespace prefab_ai {
enum class WorkMode { Discuss, Plan, Execute };
enum class Permission { ReadOnly, Confirm, AutoEdit };
inline const char* workModeName(WorkMode mode) {
    switch (mode) { case WorkMode::Discuss: return "discuss"; case WorkMode::Plan: return "plan"; default: return "execute"; }
}
inline const char* permissionName(Permission permission) {
    switch (permission) { case Permission::ReadOnly: return "readOnly"; case Permission::Confirm: return "confirm"; default: return "autoEdit"; }
}
}
