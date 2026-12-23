// 测试/评分器测试.cpp
// 评分/文件评分器 与内部算法函数直接功能测试（全平台可编译，平台差异按 constexpr 断言）：
//   · 取后缀 / 判卸载程序 / 取修改时间评分分档边界 / 取盘符加分
//   · 路径段特征（层数/位图/段命中/盘符）与 段掩码 大小写一致
//   · 拆模式 / 已关联后缀注入
//   · 关键词 AC 匹配（文件名 -10、路径 temp -15 / 下载 +12）
//   · 路径算法评分（空路径 -150、哈希文件名降分、路径关键词扣分）
//   · 取文件评分相对分差：时间新旧 10 分、目录比同名无后缀文件高 50 分、已关联后缀高于未知后缀
#include "../xunjieso.h"

#include "../平台/平台.h"
#include "../评分/评分规则.h"
#include "../评分/文件评分器.h"
#include "../评分/文件评分器内部.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

int g_断言 = 0;
int g_失败 = 0;

void 断言(bool 条件, const char* 说明) {
    ++g_断言;
    if (!条件) {
        ++g_失败;
        std::printf("  [失败] %s\n", 说明);
    }
}

void 测后缀与卸载判定() {
    using namespace 迅捷搜::评分;

    断言(文件评分器::取后缀("a.TXT") == ".txt", "取后缀 小写化含点");
    断言(文件评分器::取后缀("archive.tar.GZ") == ".gz", "取后缀 取最后一段");
    断言(文件评分器::取后缀("readme") == "", "取后缀 无后缀为空");
    断言(文件评分器::取后缀("a.") == "", "取后缀 尾点为点无后缀为空");
    断言(文件评分器::取后缀("a.1234567890") == ".1234567890", "取后缀 10 字符允许");
    断言(文件评分器::取后缀("a.12345678901") == "", "取后缀 超过 10 字符返回空");

    断言(判卸载程序("unins000.exe"), "卸载判定 常见 unins000.exe");
    断言(判卸载程序("UnInstall.LNK"), "卸载判定 大小写不敏感 .LNK");
    断言(判卸载程序("unins1.exe"), "卸载判定 最短长度 10 命中");
    断言(!判卸载程序("unins.exe"), "卸载判定 长度不足 10 拒绝");
    断言(!判卸载程序("uninstall.txt"), "卸载判定 非 exe/lnk 拒绝");
    断言(!判卸载程序("unins0+.exe"), "卸载判定 中间非字母数字拒绝");
    断言(!判卸载程序("xunins000.exe"), "卸载判定 非 unins 开头拒绝");
    断言(!判卸载程序("unins000exe"), "卸载判定 缺扩展名点拒绝");
    断言(!判卸载程序(""), "卸载判定 空名拒绝");
}

void 测时间与盘符评分() {
    using namespace 迅捷搜::评分;
    文件评分器 评;

    const std::int64_t 当前 = 1000000000;
    struct 档 {
        std::int64_t 天;
        std::int32_t 期望;
    };
    const 档 表[] = {
        {0, 5},     {5, 5},     {6, 4},     {15, 4},   {16, 3},   {30, 3},
        {31, 2},    {90, 2},    {91, 1},    {180, 1},  {181, -1}, {365, -1},
        {366, -2},  {730, -2},  {731, -5},  {10000, -5},
    };
    for (const auto& 项 : 表) {
        const std::int64_t 修改 = 当前 - 项.天 * 86400;
        const std::int32_t 实际 = 评.取修改时间评分(修改, 当前);
        断言(实际 == 项.期望, "取修改时间评分 分档边界");
        if (实际 != 项.期望) {
            std::printf("    （天数=%lld 期望=%d 实际=%d）\n",
                        static_cast<long long>(项.天), 项.期望, 实际);
        }
    }
    // 档内差 1 秒仍落本档；未来时间按 0 天（最新）处理
    断言(评.取修改时间评分(当前 - (5 * 86400 + 86399), 当前) == 5, "取修改时间评分 5 天档内 1 秒");
    断言(评.取修改时间评分(当前 - (6 * 86400), 当前) == 4, "取修改时间评分 刚过 5 天降 4");
    断言(评.取修改时间评分(当前 + 99999, 当前) == 5, "取修改时间评分 未来时间按当天 5 分");

    const std::int32_t 分C = 文件评分器::取盘符加分(static_cast<std::uint8_t>('C'));
    const std::int32_t 分D = 文件评分器::取盘符加分(static_cast<std::uint8_t>('D'));
    const std::int32_t 分E = 文件评分器::取盘符加分(static_cast<std::uint8_t>('E'));
    const std::int32_t 分F = 文件评分器::取盘符加分(static_cast<std::uint8_t>('F'));
    const std::int32_t 分G = 文件评分器::取盘符加分(static_cast<std::uint8_t>('G'));
    const std::int32_t 分0 = 文件评分器::取盘符加分(0);
    if constexpr (平台有盘符) {
        断言(分C == 0, "盘符加分 Windows C=0");
        断言(分D == 3, "盘符加分 Windows D=3");
        断言(分E == 2, "盘符加分 Windows E=2");
        断言(分F == 1, "盘符加分 Windows F=1");
        断言(分G == 0, "盘符加分 Windows 其它盘 0");
    } else {
        断言(分C == 0 && 分D == 0 && 分E == 0 && 分F == 0 && 分G == 0,
             "盘符加分 POSIX 恒 0");
        断言(分0 == 0, "盘符加分 0 恒 0");
    }
}

void 测路径段特征与掩码() {
    using namespace 迅捷搜::评分;
    const char 分隔 = 路径分隔;

    const std::string 路径 = std::string("aa") + 分隔 + "BB" + 分隔 + "cc.txt";
    路径段特征 特征;
    特征.构建(路径);
    断言(特征.层数 == 2, "路径段特征 层数=2");
    断言(特征.段命中(路径, "aa"), "路径段特征 段命中 小写");
    断言(特征.段命中(路径, "BB"), "路径段特征 段命中 大写");
    断言(特征.段命中(路径, "bb"), "路径段特征 段命中 大小写折叠");
    断言(!特征.段命中(路径, "b"), "路径段特征 段必须整段相等");
    断言(!特征.段命中(路径, ""), "路径段特征 空段名不命中");
    断言(!特征.段命中(路径, "aa/bb"), "路径段特征 不跨段");
    断言(段掩码("BB") == 段掩码("bb"), "段掩码 大小写一致");
    断言((特征.位图 & 段掩码("bb")) == 段掩码("bb"), "路径段特征 位图包含 bb 探针");
    断言((特征.位图 & 段掩码("cc.txt")) == 段掩码("cc.txt"), "路径段特征 位图包含尾段探针");
    断言((特征.位图 & 段掩码("zzz")) != 段掩码("zzz"), "路径段特征 位图不含未出现段");

    路径段特征 空;
    空.构建("");
    断言(空.层数 == 0 && 空.位图 == 0 && 空.盘符 == 0, "路径段特征 空路径全 0");
    断言(!空.段命中("", "aa"), "路径段特征 空路径段命中=false");

    const std::string 窗路径 = "C:\\Users\\Alice\\Docs\\a.txt";
    路径段特征 窗;
    窗.构建(窗路径);
    断言(窗.层数 == 4, "路径段特征 Windows 形路径层数=4");
    断言(窗.段命中(窗路径, "users"), "路径段特征 Windows 形路径段命中 users");
    断言(窗.段命中(窗路径, "ALICE"), "路径段特征 Windows 形路径段命中 ALICE");
    断言(窗.段命中(窗路径, "docs"), "路径段特征 Windows 形路径段命中 docs");
    断言(!窗.段命中(窗路径, "doc"), "路径段特征 Windows 形路径不部分命中");
    if constexpr (平台有盘符) {
        断言(窗.盘符 == static_cast<std::uint8_t>('C'), "路径段特征 Windows 形路径识别盘符 C");
    } else {
        断言(窗.盘符 == 0, "路径段特征 POSIX 下盘符恒 0");
    }
}

void 测拆模式与已关联后缀() {
    using namespace 迅捷搜::评分;
    std::string 前缀;
    std::string 必含;

    拆模式("abc*def?ghi", 前缀, 必含);
    断言(前缀 == "abc", "拆模式 前缀为首个通配前");
    断言(必含 == "abc", "拆模式 最长字面段并列取第一个");

    拆模式("a*longest?bc", 前缀, 必含);
    断言(前缀 == "a", "拆模式 前缀 a");
    断言(必含 == "longest", "拆模式 必含取最长字面段");

    拆模式("plain.txt", 前缀, 必含);
    断言(前缀 == "plain.txt", "拆模式 无通配 前缀=全模式");
    断言(必含.empty(), "拆模式 无通配 必含为空");

    拆模式("*abc?defgh", 前缀, 必含);
    断言(前缀.empty(), "拆模式 开头通配 前缀空");
    断言(必含 == "defgh", "拆模式 开头通配 必含取后半长段");

    拆模式("???", 前缀, 必含);
    断言(前缀.empty() && 必含.empty(), "拆模式 全通配 前缀与必含都空");

    文件评分器 评;
    评.置已关联后缀({".TXT", "md", "Doc"});
    断言(评.后缀是否已关联("txt"), "已关联后缀 去点并小写 txt");
    断言(评.后缀是否已关联("TXT"), "已关联后缀 查询折叠大写");
    断言(评.后缀是否已关联("md"), "已关联后缀 md");
    断言(评.后缀是否已关联("doc"), "已关联后缀 doc");
    断言(!评.后缀是否已关联("qzx"), "已关联后缀 未知后缀 false");

    文件评分器 空表;
    空表.置已关联后缀({});
    断言(!空表.后缀是否已关联("txt"), "置空已关联后缀后 txt 不再关联");
}

void 测关键词与路径算法() {
    using namespace 迅捷搜::评分;

    断言(文件名关键词得分("") == 0, "文件名关键词 空串 0");
    断言(文件名关键词得分("readme.txt") == 0, "文件名关键词 普通名 0");
    断言(文件名关键词得分("my_temp_file.txt") == -10, "文件名关键词 temp -10");
    断言(文件名关键词得分("TEMP") == -10, "文件名关键词 大写 TEMP -10");
    断言(文件名关键词得分("副本-报告.docx") == -10, "文件名关键词 中文词 副本 -10");
    断言(文件名关键词得分("template.txt") == 0, "文件名关键词 词边界内嵌不命中");

    断言(路径关键词得分("") == 0, "路径关键词 空串 0");
    断言(路径关键词得分("data/temp/file.txt") == -15, "路径关键词 temp -15");
    断言(路径关键词得分("data/下载/file.txt") == 12, "路径关键词 下载 +12");
    断言(路径关键词得分("data/node_modules/file.txt") == 0, "路径关键词 node_modules 归零");
    断言(路径关键词得分("data/normal/file.txt") == 0, "路径关键词 无关键词 0");

    扩展名分表 空表;
    断言(路径算法评分("", 空表) == -150, "路径算法评分 空路径 -150");

    const char 分隔 = 路径分隔;
    const std::string 普通 = std::string("data") + 分隔 + "readme.txt";
    const std::string 哈希 = std::string("data") + 分隔 + "8f3a9c2b7e1d4f60.txt";
    const std::int32_t 普通分 = 路径算法评分(普通, 空表);
    const std::int32_t 哈希分 = 路径算法评分(哈希, 空表);
    断言(普通分 > 哈希分, "路径算法评分 哈希形态文件名显著降分");
    if (普通分 <= 哈希分) {
        std::printf("    （普通=%d 哈希=%d）\n", 普通分, 哈希分);
    }

    const std::string 干净 = std::string("data") + 分隔 + "readme.txt";
    const std::string 脏 = std::string("data") + 分隔 + "temp" + 分隔 + "readme.txt";
    断言(路径算法评分(干净, 空表) > 路径算法评分(脏, 空表),
         "路径算法评分 含 temp 目录段降分");

    const std::string 带下载 = std::string("data") + 分隔 + "下载" + 分隔 + "readme.txt";
    断言(路径算法评分(带下载, 空表) - 路径算法评分(干净, 空表) == 12,
         "路径算法评分 下载目录 +12 分");
}

void 测文件评分相对关系() {
    using namespace 迅捷搜::评分;
    const char 分隔 = 路径分隔;
    const std::int64_t 当前 = 1000000000;

    文件评分器 评;

    const std::string 路径 = std::string("data") + 分隔 + "readme.txt";
    const std::int16_t 新文件 =
        评.取文件评分("readme.txt", 路径, false, 当前 - 2 * 86400, 当前);
    const std::int16_t 旧文件 =
        评.取文件评分("readme.txt", 路径, false, 当前 - 800 * 86400, 当前);
    断言(static_cast<int>(新文件) - static_cast<int>(旧文件) == 10,
         "取文件评分 新文件比旧文件高 10 分");
    if (static_cast<int>(新文件) - static_cast<int>(旧文件) != 10) {
        std::printf("    （新=%d 旧=%d）\n", static_cast<int>(新文件), static_cast<int>(旧文件));
    }

    const std::string 无后缀路径 = std::string("data") + 分隔 + "readme";
    const std::int16_t 目录分 = 评.取文件评分("readme", 无后缀路径, true, 当前, 当前);
    const std::int16_t 无后缀文件分 = 评.取文件评分("readme", 无后缀路径, false, 当前, 当前);
    断言(static_cast<int>(目录分) - static_cast<int>(无后缀文件分) == 50,
         "取文件评分 目录比同名无后缀文件恰高 50 分");
    if (static_cast<int>(目录分) - static_cast<int>(无后缀文件分) != 50) {
        std::printf("    （目录=%d 无后缀文件=%d）\n", static_cast<int>(目录分),
                    static_cast<int>(无后缀文件分));
    }

    const std::string 文本路径 = std::string("data") + 分隔 + "doc.txt";
    const std::string 未知路径 = std::string("data") + 分隔 + "doc.qzx";
    const std::int16_t 文本分 = 评.取文件评分("doc.txt", 文本路径, false, 当前, 当前);
    const std::int16_t 未知分 = 评.取文件评分("doc.qzx", 未知路径, false, 当前, 当前);
    断言(文本分 > 未知分, "取文件评分 已关联 .txt 高于未知后缀");
    if (文本分 <= 未知分) {
        std::printf("    （txt=%d qzx=%d）\n", static_cast<int>(文本分), static_cast<int>(未知分));
    }

    // 置环境 全空：规则表重建可重复、不崩溃、得分稳定
    文件评分器 空环境;
    空环境.置环境("", "", "", "", "", "");
    const std::int16_t 甲 = 空环境.取文件评分("readme.qzx", 未知路径, false, 当前, 当前);
    const std::int16_t 乙 = 空环境.取文件评分("readme.qzx", 未知路径, false, 当前, 当前);
    断言(甲 == 乙, "置环境全空后取文件评分稳定可重复");
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    测后缀与卸载判定();
    测时间与盘符评分();
    测路径段特征与掩码();
    测拆模式与已关联后缀();
    测关键词与路径算法();
    测文件评分相对关系();
    std::printf("=== 评分器测试：%d 项断言，%d 项失败 ===\n", g_断言, g_失败);
    return g_失败 == 0 ? 0 : 1;
}