#pragma once

#include <string>

// ============================================================================
// 业务数据校验：网关和 RPC 服务都会用它，防止非法数据进入系统。
// 这里做成头文件里的内联函数，多个 .cpp 包含也不会重复定义。
// ============================================================================

namespace game
{
// 玩家名规则：
//   1. 长度 1~32 字节；
//   2. 不能包含空白字符（<= 0x20）或 DEL（0x7f）。
// 注意：这里按字节判断，中文名虽然可以，但长度按 UTF-8 字节数计算。
inline bool ValidPlayerName(const std::string &name)
{
    // 空名字不合法。
    if (name.empty())
        return false;
    // 超过最大长度不合法。
    if (name.size() > 32)
        return false;
    // 逐个字节检查是否含空白或控制字符。
    for (char ch : name)
    {
        // 转成 unsigned char，避免负数参与比较。
        const unsigned char c = static_cast<unsigned char>(ch);
        // 0x20 是空格，0x7f 是 DEL，都不允许。
        if (c <= 0x20 || c == 0x7f)
            return false;
    }
    // 全部检查通过。
    return true;
}

// 分数规则：只接受 0 ~ 1000000000 之间的整数。
inline bool ValidScore(long long score)
{
    // 分数不能为负，也不能超过上限。
    return score >= 0 && score <= 1000000000LL;
}
} // namespace game
