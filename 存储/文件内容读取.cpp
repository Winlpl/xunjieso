// 存储/文件内容读取.cpp
// 旧源：数据库:7066-7137 `数据库_取文件内容视图`（逐条照搬判定顺序与注释口径）。
#include "文件内容读取.h"

#include "../索引/路径拼接.h"
#include "../平台/平台.h"

namespace 迅捷搜::存储 {

bool 取文件内容(const 数据库内存& 库, const 名字池& 名字, const 文件读取限制& 限制,
              std::int32_t ID, std::string& 内容,
              const std::function<bool()>& 取消) {
    内容.clear();
    if (取消 && 取消()) {
        return false;
    }
    if (库.是否目录(ID)) {
        return false;  // 旧源 :7085 目录没有正文
    }
    const std::int32_t 文件名索引 = 库.取文件名索引(ID);
    if (文件名索引 < 0 || !名字.是否有效(static_cast<std::size_t>(文件名索引))) {
        return false;
    }
    const std::string_view 文件名 = 名字.取文本(static_cast<std::size_t>(文件名索引));

    const std::int64_t 限制字节 = 限制.取读取上限字节();

    // 旧源 :7091 完整路径（父链上溯拼接；本例里失败即无法读盘）
    std::string 完整路径;
    if (!索引::取完整路径(库, 名字, ID, 完整路径)) {
        return false;
    }

    // 旧源 :7094-7105 库里记录的大小先挡一道，省一次不划算的路径拼接/名单遍历
    const std::int64_t 库里大小 = 库.取文件大小(ID);
    if (库里大小 > 限制字节) {
        return false;
    }
    if (库里大小 > 0 &&
        限制.文件是否可读取(文件名, 完整路径, 库里大小) == false) {
        return false;
    }

    // 旧源 :7108-7121 打开文件，按盘上真实大小再判一次
    std::size_t 实际字节 = 0;
    if (!平台::取文件大小(完整路径, 实际字节)) {
        return false;  // 打不开 / 目录 / 无权限
    }
    if (实际字节 > static_cast<std::size_t>(限制字节)) {
        return false;
    }
    const std::int64_t 实际大小 = static_cast<std::int64_t>(实际字节);
    // 旧源 :7122-7127 白名单条目自带的 限制大小 只有按盘上真实大小判才准；
    // 快照与实际一致时不重跑匹配（名单各几十条）
    if ((库里大小 <= 0 || 库里大小 != 实际大小) &&
        限制.文件是否可读取(文件名, 完整路径, 实际大小) == false) {
        return false;
    }

    return 平台::读取文件内容(完整路径, static_cast<std::size_t>(限制字节), 内容, 取消);
}

}  // namespace 迅捷搜::存储
