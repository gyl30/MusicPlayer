#!/usr/bin/env python3
"""验证整数状态转移的规格。需要 z3-solver。实际实现另由 QtTest 和 proptest 检查。"""
from z3 import And, Bool, If, Implies, Ints, Not, Solver, sat, unsat


def prove(name, assumptions, conclusion):
    solver = Solver()
    solver.set(timeout=10000)
    solver.add(*assumptions)
    if solver.check() != sat:
        raise AssertionError(f"{name} 的前提不可满足或求解超时")
    solver.add(Not(conclusion))
    result = solver.check()
    if result != unsat:
        raise AssertionError((name, solver.model() if result == sat else solver.reason_unknown()))
    print("已证", name)


def clamp(x, low, high):
    return If(x < low, low, If(x > high, high, x))


def playback():
    v, saved = Ints("volume saved")
    restore = If(saved == 0, 80, clamp(saved, 1, 100))
    level = clamp(v, 0, 100)
    muted = If(level > 0, 0, restore)
    resume = If(level > 0, level, restore)
    twice = If(muted > 0, 0, resume)
    prove("静音两次恢复原音量，非零记忆值合法", [v >= 0, v <= 255, saved >= 0, saved <= 255],
          And(twice == level, resume >= 1, resume <= 100, (muted == 0) == (level != 0)))

    length, pos = Ints("length pos")
    seek = clamp(pos, 0, length)
    prove("恢复和跳转不超过时长，重复限幅不改变结果", [pos >= 0, length >= 0],
          And(seek >= 0, seek <= length, clamp(seek, 0, length) == seek,
              Implies(pos <= length, seek == pos)))

    n, rank, left, right = Ints("n rank removed_before removed_after")
    # 原队列已移除当前曲目，rank 是其前方仍存活的歌曲数。
    domain = [rank >= 0, rank <= n, left >= 0, left <= rank, right >= 0, right <= n-rank]
    count, boundary = n-left-right, rank-left
    prove("再删任意子集后前后两段长度守恒，分界点合法", domain,
          And(boundary >= 0, boundary <= count, count-boundary == n-rank-right))
    old = Solver()
    old.add(*domain, n == 2, rank == 1, left == 1, right == 0,
            boundary < count, rank >= count)
    if old.check() != sat:
        raise AssertionError("未找到旧逻辑的反例")
    print("旧逻辑反例", old.model())

    first, other, current = Ints("first alternate current")
    swap = first == current
    head, replacement = If(swap, other, first), If(swap, first, other)
    prove("无重复曲目的随机队列，跨轮换首后不连播、不丢项",
          [n > 1, first != other],
          And(head != current, head != replacement,
              head + replacement == first + other, head * replacement == first * other))


def interface():
    w, side = Ints("width side")
    xp = Bool("xp")
    margin = If(xp, 13, 11)
    prove("紧凑布局扣除边框和侧栏后阈值一致", [w >= 340, side >= 0, side < w],
          (w-side-2*margin < 500) == (w-side < If(xp, 526, 522)))
    for minimum in (340, 400):
        size = clamp(w, minimum, 16384)
        prove(f"窗口尺寸下界 {minimum} 和重复恢复", [w >= 0, w < 2**32],
              And(size >= minimum, size <= 16384, clamp(size, minimum, 16384) == size))

    minutes, seconds, ms, offset = Ints("minutes seconds ms offset")
    limit = 3600000000
    raw = clamp(minutes, 0, 60000)*60000 + seconds*1000 + ms
    shifted = raw - clamp(offset, -limit, limit)
    prove("两位秒、三位毫秒的 LRC 偏移计算不溢出有符号 64 位整数",
          [minutes >= 0, seconds >= 0, seconds <= 99, ms >= 0, ms <= 999],
          And(shifted >= -limit, shifted <= 2*limit+99999, shifted < 2**63))
    a, b = Ints("a b")
    prove("同一偏移截到零后，时间顺序不反转", [a >= 0, a <= b],
          If(a < offset, 0, a-offset) <= If(b < offset, 0, b-offset))


if __name__ == "__main__":
    playback()
    interface()
