// 接口/接口公共.cpp
// 导出层公共出口工具的唯一定义（线程拷贝槽 + 空文本兜底）。
#include "接口公共.h"

#include "../公共/空文本.h"
#include "../工具/线程缓冲.h"

#include <cstring>

namespace 迅捷搜::接口 {

const char* 置文本(std::string_view 文本) {
    void* 缓冲 = 迅捷搜::工具::线程缓冲::当前线程().取固定(迅捷搜::工具::槽位_拷贝, 文本.size() + 1, false);
    if (缓冲 == nullptr) {
        return 迅捷搜::公共::空文本;
    }
    char* 目标 = static_cast<char*>(缓冲);
    if (!文本.empty()) {
        std::memcpy(目标, 文本.data(), 文本.size());
    }
    目标[文本.size()] = '\0';
    return 目标;
}

}  // namespace 迅捷搜::接口
