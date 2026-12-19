// 接口/实现_自定义字段.cpp
// 自定义字段公开 API：强类型单值读写、字段定义管理、批量 JSON 导入导出。
// 写操作走引擎写锁；读操作走统一行读守卫；fileId 必须是当前索引中的有效行。
#include "../xunjieso.h"

#include "../引擎/引擎对象.h"
#include "../工具/线程错误码.h"
#include "接口公共.h"
#include "实现_数据库_内部.h"
#include "实现_数据库_公共.h"
#include "数据库行读守卫.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace {

using 迅捷搜::工具::置错误码;
using 迅捷搜::接口::置文本;
using 迅捷搜::接口::数据库实现::行有效;
using 迅捷搜::接口::数据库内部::行读守卫;

class 字段写守卫 {
public:
    explicit 字段写守卫(xjs_engine* 引擎) : m_引擎(引擎) {
        if (m_引擎 == nullptr) {
            置错误码(XJS_ERROR_INVALID_ARG);
            return;
        }
        if (!迅捷搜::接口::数据库内部::公开写闸(m_引擎)) {
            return;
        }
        m_成功 = true;
    }
    ~字段写守卫() {
        if (m_成功 && m_引擎 != nullptr) m_引擎->锁.解写锁();
    }
    字段写守卫(const 字段写守卫&) = delete;
    字段写守卫& operator=(const 字段写守卫&) = delete;
    [[nodiscard]] explicit operator bool() const { return m_成功; }
    bool 可写() const { return m_成功; }

private:
    xjs_engine* m_引擎 = nullptr;
    bool m_成功 = false;
};

bool 读前置(xjs_engine* 引擎) {
    if (引擎 == nullptr) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return false;
    }
    return true;
}

}  // namespace

XJS_API BOOL XJS_CALL xjs_field_Create(xjs_engine* engine, const char* name, int fieldType) {
    字段写守卫 守卫(engine);
    if (!守卫) return FALSE;
    const bool 成功 = engine->自定义字段.创建(name, fieldType);
    if (!成功) 置错误码(XJS_ERROR_INVALID_ARG);
    return 成功 ? TRUE : FALSE;
}

XJS_API BOOL XJS_CALL xjs_field_Drop(xjs_engine* engine, const char* name) {
    字段写守卫 守卫(engine);
    if (!守卫) return FALSE;
    const bool 成功 = engine->自定义字段.删除(name);
    if (!成功) 置错误码(XJS_ERROR_INVALID_ARG);
    return 成功 ? TRUE : FALSE;
}

XJS_API BOOL XJS_CALL xjs_field_Rename(xjs_engine* engine, const char* oldName, const char* newName) {
    字段写守卫 守卫(engine);
    if (!守卫) return FALSE;
    const bool 成功 = engine->自定义字段.重命名(oldName, newName);
    if (!成功) 置错误码(XJS_ERROR_INVALID_ARG);
    return 成功 ? TRUE : FALSE;
}

XJS_API BOOL XJS_CALL xjs_field_Exists(xjs_engine* engine, const char* name) {
    if (!读前置(engine)) return FALSE;
    行读守卫 守卫(engine);
    if (!守卫) return FALSE;
    return engine->自定义字段.存在(name) ? TRUE : FALSE;
}

XJS_API int XJS_CALL xjs_field_GetType(xjs_engine* engine, const char* name) {
    if (!读前置(engine)) return XJS_FIELD_TYPE_UNKNOWN;
    行读守卫 守卫(engine);
    if (!守卫) return XJS_FIELD_TYPE_UNKNOWN;
    return static_cast<int>(engine->自定义字段.取类型(name));
}

XJS_API int XJS_CALL xjs_field_GetValueCount(xjs_engine* engine, const char* name) {
    if (!读前置(engine)) return -1;
    行读守卫 守卫(engine);
    if (!守卫) return -1;
    return engine->自定义字段.取条目数(name);
}

XJS_API BOOL XJS_CALL xjs_field_ClearValues(xjs_engine* engine, const char* name) {
    字段写守卫 守卫(engine);
    if (!守卫) return FALSE;
    const bool 成功 = engine->自定义字段.清空值(name);
    if (!成功) 置错误码(XJS_ERROR_INVALID_ARG);
    return 成功 ? TRUE : FALSE;
}

XJS_API BOOL XJS_CALL xjs_field_HasValue(xjs_engine* engine, const char* name, int fileId) {
    if (!读前置(engine)) return FALSE;
    行读守卫 守卫(engine);
    if (!守卫) return FALSE;
    if (!行有效(engine, fileId)) return FALSE;
    return engine->自定义字段.有值(name, fileId) ? TRUE : FALSE;
}

XJS_API BOOL XJS_CALL xjs_field_RemoveValue(xjs_engine* engine, const char* name, int fileId) {
    字段写守卫 守卫(engine);
    if (!守卫) return FALSE;
    if (name == nullptr || !行有效(engine, fileId)) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    const bool 成功 = engine->自定义字段.删除值(name, fileId);
    if (!成功) 置错误码(XJS_ERROR_INVALID_ARG);
    return 成功 ? TRUE : FALSE;
}

XJS_API int XJS_CALL xjs_field_GetValueIDs(xjs_engine* engine, const char* name, int* outIDs, int capacity) {
    if (!读前置(engine)) return -1;
    行读守卫 守卫(engine);
    if (!守卫) return -1;
    const std::vector<int> IDs = engine->自定义字段.取值ID列表(name);
    if (engine->自定义字段.取类型(name) == 迅捷搜::存储::字段类型_未知) return -1;
    const int 总数 = static_cast<int>(IDs.size());
    if (outIDs != nullptr && capacity > 0) {
        const int 复制数 = std::min(总数, capacity);
        std::copy_n(IDs.begin(), 复制数, outIDs);
    }
    return 总数;
}

namespace {

// setter 共用：先拿写锁、校验引擎/字段/类型/有效文件 ID/值合法性，再写入。
template <typename 设置函数>
BOOL 设置字段值(xjs_engine* engine, const char* name, int fileId, 设置函数&& 设置) {
    字段写守卫 守卫(engine);
    if (!守卫) return FALSE;
    if (name == nullptr || !行有效(engine, fileId)) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    if (!设置(engine->自定义字段)) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    return TRUE;
}

}  // namespace

XJS_API BOOL XJS_CALL xjs_field_SetBool(xjs_engine* engine, const char* name, int fileId, BOOL value) {
    return 设置字段值(engine, name, fileId, [&](迅捷搜::存储::自定义字段集& 集) {
        return 集.设布尔(name, fileId, value != FALSE);
    });
}

XJS_API BOOL XJS_CALL xjs_field_SetInt(xjs_engine* engine, const char* name, int fileId, int value) {
    return 设置字段值(engine, name, fileId, [&](迅捷搜::存储::自定义字段集& 集) {
        return 集.设整数(name, fileId, static_cast<std::int32_t>(value));
    });
}

XJS_API BOOL XJS_CALL xjs_field_SetInt64(xjs_engine* engine, const char* name, int fileId, int64_t value) {
    return 设置字段值(engine, name, fileId, [&](迅捷搜::存储::自定义字段集& 集) {
        return 集.设长整数(name, fileId, value);
    });
}

XJS_API BOOL XJS_CALL xjs_field_SetFloat(xjs_engine* engine, const char* name, int fileId, float value) {
    if (!std::isfinite(value)) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    return 设置字段值(engine, name, fileId, [&](迅捷搜::存储::自定义字段集& 集) {
        return 集.设单精度(name, fileId, value);
    });
}

XJS_API BOOL XJS_CALL xjs_field_SetDouble(xjs_engine* engine, const char* name, int fileId, double value) {
    if (!std::isfinite(value)) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    return 设置字段值(engine, name, fileId, [&](迅捷搜::存储::自定义字段集& 集) {
        return 集.设双精度(name, fileId, value);
    });
}

XJS_API BOOL XJS_CALL xjs_field_SetString(xjs_engine* engine, const char* name, int fileId,
                                          const char* value, int byteLength) {
    if (byteLength < 0 || byteLength > static_cast<int>(迅捷搜::存储::字符串值最大字节) ||
        (byteLength > 0 && value == nullptr)) {
        置错误码(XJS_ERROR_INVALID_ARG);
        return FALSE;
    }
    return 设置字段值(engine, name, fileId, [&](迅捷搜::存储::自定义字段集& 集) {
        return 集.设字符串(name, fileId, value, byteLength);
    });
}

XJS_API BOOL XJS_CALL xjs_field_SetDate(xjs_engine* engine, const char* name, int fileId, int epochDays) {
    return 设置字段值(engine, name, fileId, [&](迅捷搜::存储::自定义字段集& 集) {
        return 集.设日期(name, fileId, epochDays);
    });
}

XJS_API BOOL XJS_CALL xjs_field_SetTime(xjs_engine* engine, const char* name, int fileId, int millisecondsOfDay) {
    return 设置字段值(engine, name, fileId, [&](迅捷搜::存储::自定义字段集& 集) {
        return 集.设时间(name, fileId, millisecondsOfDay);
    });
}

XJS_API BOOL XJS_CALL xjs_field_SetDateTime(xjs_engine* engine, const char* name, int fileId,
                                            int64_t epochMillisecondsUtc) {
    return 设置字段值(engine, name, fileId, [&](迅捷搜::存储::自定义字段集& 集) {
        return 集.设日期时间(name, fileId, epochMillisecondsUtc);
    });
}

namespace {

template <typename 取函数>
BOOL 读取字段值(xjs_engine* engine, const char* name, int fileId, 取函数&& 取) {
    if (!读前置(engine)) return FALSE;
    行读守卫 守卫(engine);
    if (!守卫) return FALSE;
    if (name == nullptr || !行有效(engine, fileId)) return FALSE;
    return 取(engine->自定义字段) ? TRUE : FALSE;
}

}  // namespace

XJS_API BOOL XJS_CALL xjs_field_GetBool(xjs_engine* engine, const char* name, int fileId, BOOL* outValue) {
    if (outValue == nullptr) return FALSE;
    bool 值 = false;
    if (!读取字段值(engine, name, fileId, [&](const 迅捷搜::存储::自定义字段集& 集) {
            return 集.取布尔(name, fileId, 值);
        })) return FALSE;
    *outValue = 值 ? TRUE : FALSE;
    return TRUE;
}

XJS_API BOOL XJS_CALL xjs_field_GetInt(xjs_engine* engine, const char* name, int fileId, int* outValue) {
    if (outValue == nullptr) return FALSE;
    std::int32_t 值 = 0;
    if (!读取字段值(engine, name, fileId, [&](const 迅捷搜::存储::自定义字段集& 集) {
            return 集.取整数(name, fileId, 值);
        })) return FALSE;
    *outValue = static_cast<int>(值);
    return TRUE;
}

XJS_API BOOL XJS_CALL xjs_field_GetInt64(xjs_engine* engine, const char* name, int fileId, int64_t* outValue) {
    if (outValue == nullptr) return FALSE;
    std::int64_t 值 = 0;
    if (!读取字段值(engine, name, fileId, [&](const 迅捷搜::存储::自定义字段集& 集) {
            return 集.取长整数(name, fileId, 值);
        })) return FALSE;
    *outValue = 值;
    return TRUE;
}

XJS_API BOOL XJS_CALL xjs_field_GetFloat(xjs_engine* engine, const char* name, int fileId, float* outValue) {
    if (outValue == nullptr) return FALSE;
    float 值 = 0.0f;
    if (!读取字段值(engine, name, fileId, [&](const 迅捷搜::存储::自定义字段集& 集) {
            return 集.取单精度(name, fileId, 值);
        })) return FALSE;
    *outValue = 值;
    return TRUE;
}

XJS_API BOOL XJS_CALL xjs_field_GetDouble(xjs_engine* engine, const char* name, int fileId, double* outValue) {
    if (outValue == nullptr) return FALSE;
    double 值 = 0.0;
    if (!读取字段值(engine, name, fileId, [&](const 迅捷搜::存储::自定义字段集& 集) {
            return 集.取双精度(name, fileId, 值);
        })) return FALSE;
    *outValue = 值;
    return TRUE;
}

XJS_API BOOL XJS_CALL xjs_field_GetString(xjs_engine* engine, const char* name, int fileId,
                                          const char** outValue, int* outByteLength) {
    if (outValue == nullptr || outByteLength == nullptr) return FALSE;
    const char* 数据 = nullptr;
    int 长度 = 0;
    if (!读取字段值(engine, name, fileId, [&](const 迅捷搜::存储::自定义字段集& 集) {
            return 集.取字符串(name, fileId, 数据, 长度);
        })) return FALSE;
    *outValue = 数据 != nullptr ? 数据 : "";
    *outByteLength = 长度;
    return TRUE;
}

XJS_API BOOL XJS_CALL xjs_field_GetDate(xjs_engine* engine, const char* name, int fileId, int* outEpochDays) {
    if (outEpochDays == nullptr) return FALSE;
    std::int32_t 值 = 0;
    if (!读取字段值(engine, name, fileId, [&](const 迅捷搜::存储::自定义字段集& 集) {
            return 集.取日期(name, fileId, 值);
        })) return FALSE;
    *outEpochDays = static_cast<int>(值);
    return TRUE;
}

XJS_API BOOL XJS_CALL xjs_field_GetTime(xjs_engine* engine, const char* name, int fileId, int* outMillisecondsOfDay) {
    if (outMillisecondsOfDay == nullptr) return FALSE;
    std::int32_t 值 = 0;
    if (!读取字段值(engine, name, fileId, [&](const 迅捷搜::存储::自定义字段集& 集) {
            return 集.取时间(name, fileId, 值);
        })) return FALSE;
    *outMillisecondsOfDay = static_cast<int>(值);
    return TRUE;
}

XJS_API BOOL XJS_CALL xjs_field_GetDateTime(xjs_engine* engine, const char* name, int fileId,
                                            int64_t* outEpochMillisecondsUtc) {
    if (outEpochMillisecondsUtc == nullptr) return FALSE;
    std::int64_t 值 = 0;
    if (!读取字段值(engine, name, fileId, [&](const 迅捷搜::存储::自定义字段集& 集) {
            return 集.取日期时间(name, fileId, 值);
        })) return FALSE;
    *outEpochMillisecondsUtc = 值;
    return TRUE;
}

XJS_API int XJS_CALL xjs_field_GetCount(xjs_engine* engine) {
    if (!读前置(engine)) return -1;
    行读守卫 守卫(engine);
    if (!守卫) return -1;
    return static_cast<int>(engine->自定义字段.全部字段().size());
}

XJS_API const char* XJS_CALL xjs_field_GetNameAt(xjs_engine* engine, int index) {
    if (!读前置(engine)) return 置文本("");
    行读守卫 守卫(engine);
    if (!守卫) return 置文本("");
    const auto& 字段表 = engine->自定义字段.全部字段();
    if (index < 0 || static_cast<std::size_t>(index) >= 字段表.size()) return 置文本("");
    return 置文本(字段表[static_cast<std::size_t>(index)]->名称);
}

XJS_API int XJS_CALL xjs_field_GetTypeAt(xjs_engine* engine, int index) {
    if (!读前置(engine)) return XJS_FIELD_TYPE_UNKNOWN;
    行读守卫 守卫(engine);
    if (!守卫) return XJS_FIELD_TYPE_UNKNOWN;
    const auto& 字段表 = engine->自定义字段.全部字段();
    if (index < 0 || static_cast<std::size_t>(index) >= 字段表.size()) return XJS_FIELD_TYPE_UNKNOWN;
    return static_cast<int>(字段表[static_cast<std::size_t>(index)]->类型);
}