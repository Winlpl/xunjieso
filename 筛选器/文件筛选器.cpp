// 筛选器/文件筛选器.cpp
#include "文件筛选器.h"

#include "../公共/JSON文本.h"
#include "../公共/JSON读取.h"
#include "../平台/平台.h"

#include <algorithm>
#include <cctype>
#include <mutex>

namespace 迅捷搜::筛选器 {
namespace {

using 迅捷搜::公共::JSON转义;

bool 载入JSON(std::string_view JSON文本, std::array<类型成员, 文件筛选器::类型数>& 目标) {
    公共::JSON值 根;
    std::string 错误;
    if (!公共::解析JSON(JSON文本, 根, 错误) || 根.类型 != 公共::JSON类型::数组) {
        return false;
    }
    for (auto& 项 : 目标) {
        项 = 类型成员{};
    }
    std::array<bool, 文件筛选器::类型数> 类型已用{};
    for (const auto& 条目 : 根.数组) {
        if (条目.类型 != 公共::JSON类型::对象) {
            continue;
        }
        const 公共::JSON值* 类型值 = 条目.取("类型");
        if (类型值 == nullptr || !类型值->是整数 || 类型值->整数值 < 0 || 类型值->整数值 > 255) {
            continue;  // 旧源 文件筛选器:78-82：越界/非整数类型整条跳过（防字节回绕覆盖保留槽）
        }
        const auto 类型 = static_cast<std::uint8_t>(类型值->整数值);
        if (类型已用[类型]) {
            continue;  // 旧源同款：重复类型先到先得
        }
        类型已用[类型] = true;
        auto& 成员 = 目标[类型];
        成员.类型 = 类型;
        成员.名称 = std::string(条目.取文本("名称"));
        // 图标主键由宿主解释（内置:… / 插件:id/标识）；引擎只做不透明存取，
        // 旧文件缺这个键时留空，保证分类/后缀行为与升级前一致。
        成员.图标 = std::string(条目.取文本("图标"));
        if (成员.图标.empty()) {
            成员.图标 = std::string(条目.取文本("icon"));
        }
        if (成员.图标.size() > 512) {
            成员.图标.resize(512);
        }
        if (类型 == 文件筛选器::类型_全部 || 类型 == 文件筛选器::类型_目录) {
            成员.后缀.clear();  // 旧源：保留槽不允许后缀
        } else {
            成员.后缀 = std::string(条目.取文本("后缀"));
        }
    }
    return true;
}

using 迅捷搜::平台::默认快捷方式后缀预设;
using 迅捷搜::平台::默认程序后缀预设;
using 迅捷搜::平台::默认压缩包后缀预设;

}  // namespace

文件筛选器::文件筛选器() {
    从JSON(默认JSON());
}

bool 文件筛选器::从JSON(std::string_view JSON文本) {
    std::array<类型成员, 类型数> 新数组;
    if (!载入JSON(JSON文本, 新数组)) {
        if (!载入JSON(默认JSON(), 新数组)) {
            return false;
        }
    }
    std::unique_lock<std::shared_mutex> 锁(m_锁);
    m_数组 = std::move(新数组);
    m_后缀表.clear();
    m_后缀表.reserve(1024);
    for (std::size_t 类型 = 1; 类型 < 类型数; ++类型) {
        if (类型 == 类型_目录) continue;
        const auto& 成员 = m_数组[类型];
        if (成员.名称.empty() || 成员.后缀.empty()) continue;
        std::size_t 起点 = 0;
        while (起点 <= 成员.后缀.size()) {
            const std::size_t 逗号 = 成员.后缀.find(',', 起点);
            const std::size_t 终点 = 逗号 == std::string::npos ? 成员.后缀.size() : 逗号;
            std::string_view 项(成员.后缀.data() + 起点, 终点 - 起点);
            while (!项.empty() && (项.front() == ' ' || 项.front() == '\t')) 项.remove_prefix(1);
            while (!项.empty() && (项.back() == ' ' || 项.back() == '\t')) 项.remove_suffix(1);
            if (!项.empty()) {
                std::string 大写项(项);
                for (char& 字符 : 大写项) {
                    字符 = static_cast<char>(std::toupper(static_cast<unsigned char>(字符)));
                }
                m_后缀表.emplace(std::move(大写项), static_cast<std::uint8_t>(类型));
            }
            if (逗号 == std::string::npos) break;
            起点 = 逗号 + 1;
        }
    }
    m_修订号.fetch_add(1, std::memory_order_release);
    return true;
}

std::string 文件筛选器::取JSON() const {
    std::shared_lock<std::shared_mutex> 锁(m_锁);
    std::string JSON = "[";
    bool 首项 = true;
    for (std::size_t 类型 = 0; 类型 < 类型数; ++类型) {
        const auto& 成员 = m_数组[类型];
        if (成员.名称.empty()) {
            continue;
        }
        if (!首项) {
            JSON += ",";
        }
        首项 = false;
        JSON += "{\"名称\":\"";
        JSON += JSON转义(成员.名称);
        JSON += "\",\"类型\":";
        JSON += std::to_string(类型);
        JSON += ",\"后缀\":\"";
        JSON += JSON转义(成员.后缀);
        JSON += "\"";
        if (!成员.图标.empty()) {
            JSON += ",\"图标\":\"";
            JSON += JSON转义(成员.图标);
            JSON += "\"";
        }
        JSON += "}";
    }
    JSON += "]";
    return JSON;
}

int 文件筛选器::取项目名称索引(std::string_view 名称) const {
    std::shared_lock<std::shared_mutex> 锁(m_锁);
    for (std::size_t 类型 = 0; 类型 < 类型数; ++类型) {
        if (!m_数组[类型].名称.empty() && m_数组[类型].名称 == 名称) {
            return static_cast<int>(类型);
        }
    }
    return -1;
}

std::uint8_t 文件筛选器::取项目名称类型(std::string_view 名称) const {
    const int 类型 = 取项目名称索引(名称);
    if (类型 != -1) {
        return static_cast<std::uint8_t>(类型);
    }
    if (名称 == "全部") {
        return 类型_全部;
    }
    if (名称 == "目录" || 名称 == "文件夹") {
        return 类型_目录;
    }
    return 类型_全部;  // 旧源：未知名称按全部处理
}

std::uint8_t 文件筛选器::取后缀类型(std::string_view 后缀) const {
    if (后缀.empty()) {
        return 类型_全部;
    }
    std::string 大写后缀(后缀);
    for (char& 字符 : 大写后缀) {
        字符 = static_cast<char>(std::toupper(static_cast<unsigned char>(字符)));
    }
    std::shared_lock<std::shared_mutex> 锁(m_锁);
    const auto 命中 = m_后缀表.find(大写后缀);
    return 命中 == m_后缀表.end() ? 类型_全部 : 命中->second;
}

std::string 文件筛选器::取类型名称(std::uint8_t 类型) const {
    std::shared_lock<std::shared_mutex> 锁(m_锁);
    const auto& 成员 = m_数组[类型];
    if (!成员.名称.empty()) {
        return 成员.名称;
    }
    return 类型 == 类型_目录 ? std::string("目录") : std::string("全部");
}

void 文件筛选器::复制类型名称表(std::array<std::string, 类型数>& 输出) const {
    std::shared_lock<std::shared_mutex> 锁(m_锁);
    for (std::size_t 类型 = 0; 类型 < 类型数; ++类型) {
        const auto& 成员 = m_数组[类型];
        if (!成员.名称.empty()) {
            输出[类型] = 成员.名称;
        } else {
            输出[类型] = 类型 == 类型_目录 ? std::string("目录") : std::string("全部");
        }
    }
}

std::string_view 文件筛选器::默认JSON() {
    static const std::string JSON文本 = [] {
        std::string JSON = R"JSON([
{"名称":"全部","类型":0,"图标":"内置:全部"},
{"名称":"文件夹","类型":255,"图标":"内置:文件夹"},
{"名称":"快捷方式","类型":100,"后缀":")JSON";
        JSON += 默认快捷方式后缀预设();
        JSON += R"JSON(","图标":"内置:LNK"},
{"名称":"程序","类型":99,"后缀":")JSON";
        JSON += 默认程序后缀预设();
        JSON += R"JSON(","图标":"内置:EXE"},
{"名称":"音频","类型":98,"后缀":"AAC,APE,CDA,CUE,FLAC,M4A,MP3,NCM,OGG,WAV,WMA","图标":"内置:MP3"},
{"名称":"视频","类型":97,"后缀":"AVI,MP4,MOV,WMV,FLV,MKV,RMVB,3GP,ASF,M4V,VOB,M2TS,TS,WEBM,F4V,M4P,MPEG,MPG,DIVX,XVID,M2T,M2V,MTS,MPV,OGV,RM,QT,H3D,NSV","图标":"内置:MP4"},
{"名称":"图片","类型":96,"后缀":"BMP,GIF,JPG,JPEG,PNG,ICO,TIFF,PSD,SVG,WEBP,PCX,TGA,EXIF,FPX,CDR,PCD,DXF,UFO,EPS,AI,HDRI,RAW,WMF,FLIC,EMF","图标":"内置:PNG"},
{"名称":"文档","类型":80,"后缀":"txt,html,cpp,ini,xml,csc,md,markdown","图标":"内置:TXT"},
{"名称":"办公","类型":79,"后缀":"doc,csv,pdf,pptx,ppt,docx,doc,xlsx,xls,et,ett,xlt,xlsm,dbf,prn","图标":"内置:DOCX"},
{"名称":"压缩包","类型":60,"后缀":")JSON";
        JSON += 默认压缩包后缀预设();
        JSON += R"JSON(","图标":"内置:ZIP"}
])JSON";
        return JSON;
    }();
    return JSON文本;
}

}  // namespace 迅捷搜::筛选器
