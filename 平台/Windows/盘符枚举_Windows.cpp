#include "盘符枚举_Windows.h"

#include "../../索引/U盘枚举器.h"
#include "../../工具/系统关联后缀.h"
#include "卷MFT_Windows.h"

#include <windows.h>

#include <cctype>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <string>
#include <vector>

namespace 迅捷搜::平台::Windows {
namespace {

// 读环境变量并转 UTF-8（不带尾分隔符；缺失返回空 → 旧口径该条前缀规则整条失效）
std::string 环境路径(const wchar_t* 名) {
    wchar_t 缓冲[1024] = {};
    const DWORD 长 = ::GetEnvironmentVariableW(名, 缓冲, static_cast<DWORD>(std::size(缓冲)));
    if (长 == 0 || 长 >= std::size(缓冲)) {
        return {};
    }
    std::string 输出;
    输出.resize(长 * 4);
    const int 实际 = ::WideCharToMultiByte(CP_UTF8, 0, 缓冲, static_cast<int>(长), 输出.data(),
                                          static_cast<int>(输出.size()), nullptr, nullptr);
    if (实际 <= 0) {
        return {};
    }
    输出.resize(static_cast<std::size_t>(实际));
    return 输出;
}

}  // namespace

bool 枚举分区_NTFS(迅捷搜::存储::数据库内存& 内存, 迅捷搜::存储::名字池& 名字, 迅捷搜::索引::索引集合& 索引,
                   std::string_view 盘符字母, const std::function<bool()>& 是否停止,
                   std::int64_t 当前时间, 迅捷搜::索引::盘符枚举结果& 结果, std::string& 错误,
                   const 迅捷搜::索引::盘符枚举器::枚举进度& 进度,
                   std::uint32_t 流缓冲字节, int 在飞读取数) {
    结果 = 迅捷搜::索引::盘符枚举结果{};
    MFT卷 卷;
    std::wstring 盘符(1, static_cast<wchar_t>(盘符字母.empty() ? L'C' : 盘符字母[0]));
    if (!卷.打开(盘符)) {
        错误 = 卷.错误();
        return false;
    }
    // 遍历参数覆盖（0 = 生产默认）：由调用方从引擎运行期参数透传下来。
    if (流缓冲字节 != 0) {
        卷.设置流缓冲字节(流缓冲字节);
    }
    if (在飞读取数 > 0) {
        卷.设置在飞读取数(在飞读取数);
    }

    评分::文件评分器 评分器;
    评分器.置环境(环境路径(L"SystemRoot"), 环境路径(L"ProgramFiles"), 环境路径(L"ProgramFiles(x86)"),
                  环境路径(L"ProgramData"), 环境路径(L"LOCALAPPDATA"), 环境路径(L"USERPROFILE"));
    评分器.置已关联后缀(工具::枚举系统已关联后缀());

    迅捷搜::索引::盘符枚举器 枚举器(内存, 名字, 索引, 评分器);
    const 迅捷搜::索引::MFT记录驱动 驱动 =
        [&卷](const std::function<bool(const 迅捷搜::索引::MFT记录&, std::size_t, std::size_t)>& 回调) {
            return 卷.枚举(回调);
        };
    结果 = 枚举器.枚举分区(盘符字母, 驱动, 是否停止, 当前时间, 进度);
    卷.关闭();

    if (!结果.成功) {
        if (结果.已停止) {
            错误 = "用户停止";
        } else if (结果.读盘失败) {
            错误 = "读盘失败";
        } else {
            错误 = "入库失败（回滚）";
        }
        return false;
    }
    return true;
}

bool 枚举分区_U盘(迅捷搜::存储::数据库内存& 内存, 迅捷搜::存储::名字池& 名字,
                 迅捷搜::索引::索引集合& 索引, char 盘符字母,
                 const std::function<bool()>& 是否停止, std::int64_t 当前时间,
                 迅捷搜::索引::U盘枚举结果& 结果, std::string& 错误,
                 std::function<void(std::size_t)> 进度) {
    结果 = 迅捷搜::索引::U盘枚举结果{};
    const char 大写 = (盘符字母 >= 'a' && 盘符字母 <= 'z')
                         ? static_cast<char>(盘符字母 - 'a' + 'A')
                         : 盘符字母;

    auto 卷源 = 创建卷提供器();
    bool 可移动 = false;
    for (const 卷信息& 卷 : 卷源->枚举卷()) {
        if (卷.盘符 == 大写) {
            可移动 = 卷.类型 == static_cast<int>(卷类型::可移动);
            break;
        }
    }
    if (!可移动) {
        错误 = "不是可移动卷（DRIVE_REMOVABLE）";
        return false;
    }

    auto 遍历器 = 创建目录遍历器();
    auto 路径 = 创建路径语义();
    评分::文件评分器 评分器;
    评分器.置环境(环境路径(L"SystemRoot"), 环境路径(L"ProgramFiles"), 环境路径(L"ProgramFiles(x86)"),
                  环境路径(L"ProgramData"), 环境路径(L"LOCALAPPDATA"), 环境路径(L"USERPROFILE"));
    评分器.置已关联后缀(工具::枚举系统已关联后缀());

    索引::U盘枚举器 枚举器(内存, 名字, 索引, 评分器, *遍历器, *路径, true, std::move(进度));
    结果 = 枚举器.枚举分区(大写, 是否停止, 当前时间, 错误);
    return 结果.成功;
}

}  // namespace 迅捷搜::平台::Windows
