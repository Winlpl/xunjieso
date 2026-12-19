// 测试/tools/API监听冒烟.cpp
// 目的：真目录上验证「ReadDirectoryChangesW → 压入普通监听事件」四种动作（新建/修改/重命名/删除）。
// 用法：xjs_api_smoke  （不需要管理员：监听 %TEMP% 下的临时目录）
#include "../../平台/Windows/API监听_Windows.h"
#include "../../同步/同步队列.h"

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

namespace {

std::string 宽转UTF8(const std::wstring& 文本) {
    if (文本.empty()) {
        return {};
    }
    const int 字节数 = ::WideCharToMultiByte(CP_UTF8, 0, 文本.c_str(), static_cast<int>(文本.size()),
                                             nullptr, 0, nullptr, nullptr);
    std::string 输出(static_cast<std::size_t>(字节数), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, 文本.c_str(), static_cast<int>(文本.size()), 输出.data(), 字节数,
                          nullptr, nullptr);
    return 输出;
}

void 稍等(int 毫秒) { std::this_thread::sleep_for(std::chrono::milliseconds(毫秒)); }

}  // namespace

int main() {
    wchar_t 临时目录[MAX_PATH] = {};
    ::GetTempPathW(MAX_PATH, 临时目录);
    const std::wstring 探测目录 = std::wstring(临时目录) + L"xjs_api_probe";
    ::CreateDirectoryW(探测目录.c_str(), nullptr);
    std::printf("[目录] %s\n", 宽转UTF8(探测目录).c_str());

    迅捷搜::同步::同步队列 队列;
    迅捷搜::平台::Windows::API监听线程 监听(探测目录, 队列);
    监听.启动();
    for (int 次数 = 0; 次数 < 150 && 监听.取打开状态() == 0; ++次数) {
        稍等(2);
    }
    if (监听.取打开状态() != 1) {
        std::printf("[打开] 失败\n");
        监听.停止();
        return 2;
    }
    std::printf("[打开] 成功\n");
    稍等(100);

    // 1) 新建 + 写入（应产生 新建 与 修改）
    const std::wstring 文件甲 = 探测目录 + L"\\a.txt";
    {
        HANDLE 文件 = ::CreateFileW(文件甲.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
        if (文件 != INVALID_HANDLE_VALUE) {
            ::WriteFile(文件, "hello", 5, nullptr, nullptr);
            ::CloseHandle(文件);
        }
    }
    稍等(200);

    // 2) 重命名 a.txt → b.txt
    const std::wstring 文件乙 = 探测目录 + L"\\b.txt";
    ::MoveFileExW(文件甲.c_str(), 文件乙.c_str(), MOVEFILE_REPLACE_EXISTING);
    稍等(200);

    // 3) 删除 b.txt
    ::DeleteFileW(文件乙.c_str());
    稍等(300);

    监听.停止();
    const auto 累 = 监听.取累计();
    std::printf("[批次] %zu 通知=%zu 压入=%zu 溢出=%zu 读错误=%zu\n", 累.批次, 累.通知, 累.压入,
                累.溢出, 累.读错误);

    std::size_t 新建数 = 0, 修改数 = 0, 删除数 = 0, 重命名数 = 0;
    std::printf("[队列] %zu\n", 队列.数量());
    auto 事件 = 队列.弹出(-1);
    while (事件.has_value()) {
        const int 类型 = static_cast<int>(事件->变化类型);
        if (类型 == 1) ++新建数;
        if (类型 == 3) ++修改数;
        if (类型 == 2) ++删除数;
        if (类型 == 4) ++重命名数;
        if (事件->新文件路径.find("a.txt") != std::string::npos ||
            事件->新文件路径.find("b.txt") != std::string::npos ||
            事件->旧文件路径.find("a.txt") != std::string::npos) {
            std::printf("  类型=%d 新=%s 旧=%s\n", 类型, 事件->新文件路径.c_str(),
                        事件->旧文件路径.c_str());
        }
        事件 = 队列.弹出(-1);
    }
    std::printf("[统计] 新建=%zu 修改=%zu 删除=%zu 重命名=%zu\n", 新建数, 修改数, 删除数, 重命名数);
    std::printf("[结果] %s\n", (新建数 >= 1 && 删除数 >= 1 && 重命名数 >= 1) ? "通过" : "不完整");

    ::RemoveDirectoryW(探测目录.c_str());
    return (新建数 >= 1 && 删除数 >= 1 && 重命名数 >= 1) ? 0 : 3;
}
