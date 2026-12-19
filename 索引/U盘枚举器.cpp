#include "U盘枚举器.h"

#include "评分回填.h"

namespace 迅捷搜::索引 {
namespace {

constexpr std::int32_t 文件类型_目录 = 255;
constexpr std::int32_t 文件类型_未知 = 1;  // 扫描期初值；ScanPath/SetFilterJSON 收尾按后缀重算（D-153）
constexpr std::int32_t 属性_重解析点 = 0x400;
constexpr std::int64_t 百纳秒到秒 = 10000000;

std::int64_t 文件时间转数据库(std::int64_t 文件时间) noexcept {
    return 文件时间 <= 0 ? 0 : 文件时间 / 百纳秒到秒;
}

}  // namespace

U盘枚举器::U盘枚举器(存储::数据库内存& 内存, 存储::名字池& 名字, 索引::索引集合& 索引,
                   const 评分::文件评分器& 评分器, 平台::目录遍历器& 遍历器, 平台::路径语义& 路径,
                   bool 复检可移动, std::function<void(std::size_t)> 进度)
    : m_内存(内存), m_名字(名字), m_索引(索引), m_评分器(评分器), m_遍历器(遍历器), m_路径(路径),
      m_入库器(内存, 名字, 索引), m_复检可移动(复检可移动), m_进度(std::move(进度)) {}

// 返回：-1 停止，0 跳过（查重/失败），1 入库，2 入库但不递归（重解析点）
int U盘枚举器::插入项(const 平台::目录项& 项, const std::string& 完整路径, std::int32_t 父ID,
                    std::int32_t& 新ID) {
    ++m_已遍历数;
    // P2-17 / U盘枚举:155-158：每 8192 条上报一次已遍历数（进度条由上层换算并封顶 99）。
    if (m_进度 && (m_已遍历数 % 8192) == 0) {
        m_进度(m_已遍历数);
    }
    枚举项 行;
    // D-460：无 FRN 介质改领数据库路径托管号（高 16 位恒 0、低 48 位单调递增不复用）；
    // 不再用完整路径 CRC64，目录改名/移动无需重算子树编号。
    行.文件编号 = m_内存.分配路径托管号();
    行.父目录编号 = m_内存.取文件编号(父ID);  // 父行编号即回填键（U 盘无 MFT 编号）
    行.文件名 = 项.名称;
    行.目录 = 项.是目录;
    行.创建时间 = 文件时间转数据库(项.创建时间);
    行.修改时间 = 文件时间转数据库(项.修改时间);
    行.访问时间 = 文件时间转数据库(项.访问时间);
    行.文件属性 = static_cast<std::int32_t>(项.属性);
    if (项.是目录) {
        行.文件大小 = 0;
        行.文件类型 = 文件类型_目录;
    } else {
        行.文件大小 = static_cast<std::int64_t>(项.大小);
        行.文件类型 = 文件类型_未知;
    }

    新ID = m_入库器.添加项(行);
    if (新ID < 0) {
        return 0;  // 同父同名重复
    }
    if (项.是目录) {
        m_目录ID表[完整路径] = 新ID;
        if ((项.属性 & 属性_重解析点) != 0) {
            return 2;  // junction/符号链接：入库但不递归
        }
    }
    return 1;
}

bool U盘枚举器::递归(const std::string& 目录, std::int32_t 父ID,
                    const std::function<bool()>& 是否停止, U盘枚举结果& 结果) {
    const char 分隔 = m_路径.分隔符();
    const bool 打开 = m_遍历器.枚举(目录, [&](const 平台::目录项& 项) {
        if (是否停止 && 是否停止()) {
            结果.已停止 = true;
            return false;
        }
        if (项.名称.empty()) {
            return true;
        }
        std::string 完整路径 = 目录;
        if (!完整路径.empty() && 完整路径.back() != 分隔) {
            完整路径.push_back(分隔);
        }
        完整路径 += 项.名称;

        std::int32_t 新ID = -1;
        const int 控制 = 插入项(项, 完整路径, 父ID, 新ID);
        if (控制 < 0) {
            结果.已停止 = true;
            return false;
        }
        if (控制 == 0) {
            ++结果.跳过数;
            return true;
        }
        ++结果.入库数;
        if (控制 == 2) {
            ++结果.剪枝数;
            return true;
        }
        if (项.是目录 && 新ID >= 0) {
            递归(完整路径, 新ID, 是否停止, 结果);
        }
        return !结果.已停止;
    });
    return 打开;
}

U盘枚举结果 U盘枚举器::枚举分区(char 盘符, const std::function<bool()>& 是否停止, std::int64_t 当前时间,
                              std::string& 错误) {
    U盘枚举结果 结果;
    m_已遍历数 = 0;
    m_目录ID表.clear();

    const char 大写 = (盘符 >= 'a' && 盘符 <= 'z') ? static_cast<char>(盘符 - 'a' + 'A') : 盘符;
    // U盘/非 NTFS 卷没有 MFT，根行不冒用 NTFS 根 FILEID，和子项一起领路径托管号。
    if (m_入库器.开始盘符(std::string(1, 大写), true) < 0) {
        错误 = "写入盘符根行失败";
        return 结果;
    }
    m_盘符ID = m_入库器.盘符ID();
    const std::size_t 起始 = m_入库器.起始索引();
    const std::string 根 = m_路径.卷根(大写);
    m_目录ID表[根] = m_盘符ID;

    const bool 打开 = 递归(根, m_盘符ID, 是否停止, 结果);
    if (结果.已停止) {
        // 目录遍历器在回调返回 false（含用户停止）时同样返回 false，先判停止，
        // 否则会被当成“根目录打不开”误报读盘失败（差异见 盘符枚举器 的 用户停止 分支）。
        m_入库器.回滚盘符();  // 旧源 U盘枚举:106-116 整段回滚
        错误 = "用户停止";
        return 结果;
    }
    if (!打开) {
        m_入库器.回滚盘符();
        结果.读盘失败 = true;
        错误 = "根目录打不开";
        return 结果;
    }
    // P2-16 / U盘枚举:65-68：枚举完成后复检可移动性，拔盘则整段回滚。
    if (迅捷搜::平台::平台有盘符() && m_复检可移动) {
        if (迅捷搜::平台::取盘符卷类型(大写) !=
            static_cast<int>(迅捷搜::平台::卷类型::可移动)) {
            m_入库器.回滚盘符();
            结果.读盘失败 = true;
            错误 = "枚举后盘符已不可移动（拔盘回滚）";
            return 结果;
        }
    }
    if (!m_入库器.完成盘符(true)) {
        m_入库器.回滚盘符();
        错误 = "入库失败（回滚）";
        return 结果;
    }

    回填文件评分(m_内存, m_名字, m_评分器, 起始, 当前时间);
    结果.成功 = true;
    return 结果;
}

}  // namespace 迅捷搜::索引
