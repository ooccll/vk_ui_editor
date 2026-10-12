#pragma once

namespace prefab_ai {
enum class Permission { ReadOnly, Confirm, AutoEdit };
inline const char* permissionName(Permission permission) {
    switch (permission) { case Permission::ReadOnly: return "readOnly"; case Permission::Confirm: return "confirm"; default: return "autoEdit"; }
}
}
