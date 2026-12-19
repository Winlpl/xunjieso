// 平台/线程池.cpp
#include "线程池.h"

namespace 迅捷搜::平台 {

线程池::线程池() = default;

线程池::~线程池() { 销毁(); }

void 线程池::启动(int 最大核心数, int 优先级) {
    销毁();
    const int 线程数 = (最大核心数 > 0) ? 最大核心数 : tbb::task_arena::automatic;
    tbb::task_arena::priority 等级 = tbb::task_arena::priority::normal;
    if (优先级 == 0) {
        等级 = tbb::task_arena::priority::low;
    } else if (优先级 == 2) {
        等级 = tbb::task_arena::priority::high;
    }
    // 与旧源一致：task_arena(最大并发, 保留槽 0, 优先级)
    m_竞技场 = new tbb::task_arena(线程数, 0, 等级);
}

void 线程池::销毁() {
    delete m_竞技场;
    m_竞技场 = nullptr;
}

int 线程池::取线程数() const { return (m_竞技场 != nullptr) ? m_竞技场->max_concurrency() : 0; }

任务组::任务组() : m_上下文(new tbb::task_group_context()) {}

任务组::~任务组() {
    delete m_上下文;
    m_上下文 = nullptr;
}

void 任务组::停止执行() {
    if (m_上下文 != nullptr) {
        m_上下文->cancel_group_execution();
    }
}

void 任务组::重置() {
    if (m_上下文 != nullptr) {
        m_上下文->reset();
    }
}

bool 任务组::是否已取消() const {
    return m_上下文 != nullptr && m_上下文->is_group_execution_cancelled();
}

}  // namespace 迅捷搜::平台
