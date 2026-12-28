// 存储/文档抽取/文档文本提取.cpp
#include "文档文本提取.h"

#include <functional>

#include "复合文档.h"
#include "OOXML文本.h"
#include "UTF转换.h"
#include "Word二进制文本.h"
#include "Excel二进制文本.h"
#include "PowerPoint二进制文本.h"

namespace 迅捷搜::存储 {
namespace {

enum class 文档类别 {
    不支持,
    文字处理,
    电子表格,
    演示文稿,
};

文档类别 按扩展名分类(std::string_view 文件名) {
    const std::size_t 点 = 文件名.rfind('.');
    if (点 == std::string_view::npos || 点 + 1 >= 文件名.size()) {
        return 文档类别::不支持;
    }
    const std::string 扩展 = 文档抽取::ASCII小写(文件名.substr(点 + 1));
    if (扩展 == "doc" || 扩展 == "dot" || 扩展 == "docx" || 扩展 == "docm" || 扩展 == "dotx" || 扩展 == "dotm") {
        return 文档类别::文字处理;
    }
    if (扩展 == "xls" || 扩展 == "xlt" || 扩展 == "xlsx" || 扩展 == "xlsm" || 扩展 == "xltx" || 扩展 == "xltm") {
        return 文档类别::电子表格;
    }
    if (扩展 == "ppt" || 扩展 == "pot" || 扩展 == "pptx" || 扩展 == "pptm" || 扩展 == "potx" || 扩展 == "potm") {
        return 文档类别::演示文稿;
    }
    return 文档类别::不支持;
}

bool 是ZIP容器(std::string_view 原始字节) {
    if (原始字节.size() < 4 || 原始字节[0] != 'P' || 原始字节[1] != 'K') {
        return false;
    }
    const unsigned char 第三 = static_cast<unsigned char>(原始字节[2]);
    const unsigned char 第四 = static_cast<unsigned char>(原始字节[3]);
    return (第三 == 0x03 && 第四 == 0x04) || (第三 == 0x05 && 第四 == 0x06) || (第三 == 0x07 && 第四 == 0x08);
}

bool 是CFB容器(std::string_view 原始字节) {
    static constexpr unsigned char 签名[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
    if (原始字节.size() < 8) {
        return false;
    }
    for (int 索引 = 0; 索引 < 8; ++索引) {
        if (static_cast<unsigned char>(原始字节[索引]) != 签名[索引]) {
            return false;
        }
    }
    return true;
}

}  // namespace

bool 是文档文件名(std::string_view 文件名) {
    return 按扩展名分类(文件名) != 文档类别::不支持;
}

bool 抽取文档文本(std::string_view 文件名, std::string_view 原始字节, std::string& 输出, std::size_t 输出上限,
                  const std::function<bool()>& 取消) {
    输出.clear();
    const 文档类别 类别 = 按扩展名分类(文件名);
    if (类别 == 文档类别::不支持 || 原始字节.empty()) {
        return false;
    }
    if (文档抽取::已请求取消(取消)) {
        return false;
    }
    文档抽取::文本输出 缓冲(输出上限);
    using namespace 文档抽取;

    if (是ZIP容器(原始字节)) {
        switch (类别) {
            case 文档类别::文字处理:
                if (!抽取WordXML文本(原始字节, 缓冲, 取消)) {
                    return false;
                }
                break;
            case 文档类别::电子表格:
                if (!抽取ExcelXML文本(原始字节, 缓冲, 取消)) {
                    return false;
                }
                break;
            case 文档类别::演示文稿:
                if (!抽取PowerPointXML文本(原始字节, 缓冲, 取消)) {
                    return false;
                }
                break;
            default:
                return false;
        }
    } else if (是CFB容器(原始字节)) {
        复合文档 文档;
        if (!文档.打开(原始字节)) {
            return false;
        }
        bool 成功 = false;
        switch (类别) {
            case 文档类别::文字处理:
                成功 = 抽取Word二进制文本(文档, 缓冲, 取消);
                break;
            case 文档类别::电子表格:
                成功 = 抽取Excel二进制文本(文档, 缓冲, 取消);
                break;
            case 文档类别::演示文稿:
                成功 = 抽取PowerPoint二进制文本(文档, 缓冲, 取消);
                break;
            default:
                return false;
        }
        if (!成功) {
            return false;
        }
    } else {
        return false;  // 真实格式与扩展名类别不匹配，或格式不受支持
    }
    if (已请求取消(取消)) {
        return false;
    }
    输出 = 缓冲.取走文本();
    return true;
}

}  // namespace 迅捷搜::存储