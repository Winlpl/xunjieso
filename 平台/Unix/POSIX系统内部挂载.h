// 平台/Unix/POSIX系统内部挂载.h
// macOS APFS 内部卷判定：卷枚举（平台_POSIX_卷与路径.cpp）与目录遍历
// （平台_POSIX.cpp）必须共用同一份口径，避免 /System/Volumes/* 在“我的电脑”
// 与根卷遍历里重复出现。
#pragma once

#include <string>

namespace 迅捷搜::平台 {

inline bool 是系统内部挂载点(const std::string& 挂载点) {
    if (挂载点.rfind("/System/Volumes/", 0) == 0) {
        return true;
    }
    return 挂载点.rfind("/Volumes/.", 0) == 0;
}

}  // namespace 迅捷搜::平台