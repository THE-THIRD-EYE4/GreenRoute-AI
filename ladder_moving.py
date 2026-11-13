import sys
from collections import deque


def solve():
    data = sys.stdin.read().split()
    if len(data) < 2:
        print("Impossible")
        return
    m, n = int(data[0]), int(data[1])
    # Grid rows may be space-separated ("I I E") or compact ("IIE") - handle both.
    chars = [ch for ch in "".join(data[2:]) if ch in "ILBE"]
    if m <= 0 or n <= 0 or len(chars) < m * n:
        print("Impossible")
        return
    grid = [chars[i * n:(i + 1) * n] for i in range(m)]

    src = [(r, c) for r in range(m) for c in range(n) if grid[r][c] == 'I']
    dst = [(r, c) for r in range(m) for c in range(n) if grid[r][c] == 'L']
    if not src or not dst or len(src) != len(dst):
        print("Impossible")
        return

    def to_state(cells):
        rows = {r for r, _ in cells}
        cols = {c for _, c in cells}
        r0 = min(rows)
        c0 = min(cols)
        if len(rows) == 1:
            return (r0, c0, 0)  # horizontal
        return (r0, c0, 1)      # vertical

    L = len(src)
    start = to_state(src)
    goal = to_state(dst)
    if start == goal:
        print(0)
        return

    free = [[grid[r][c] != 'B' for c in range(n)] for r in range(m)]

    def fits(r, c, o):
        if o == 0:
            if r < 0 or r >= m or c < 0 or c + L > n:
                return False
            return all(free[r][c + k] for k in range(L))
        if c < 0 or c >= n or r < 0 or r + L > m:
            return False
        return all(free[r + k][c] for k in range(L))

    def square_free(r0, c0):
        if r0 < 0 or c0 < 0 or r0 + L > m or c0 + L > n:
            return False
        for r in range(r0, r0 + L):
            for c in range(c0, c0 + L):
                if not free[r][c]:
                    return False
        return True

    dist = {start: 0}
    q = deque([start])
    while q:
        state = q.popleft()
        r, c, o = state
        d = dist[state]
        nxt = []
        # Slide one cell in 4 directions, keeping orientation.
        for dr, dc in ((1, 0), (-1, 0), (0, 1), (0, -1)):
            if fits(r + dr, c + dc, o):
                nxt.append((r + dr, c + dc, o))
        # Rotate 90 degrees about either end; the L x L square spanned by the
        # current and rotated positions must be completely free.
        if o == 0:
            # horizontal row r, cols c..c+L-1 -> vertical at col c or c+L-1,
            # extending down (rows r..) or up (rows r-L+1..)
            for top in (r, r - L + 1):
                if square_free(top, c):
                    for col in (c, c + L - 1):
                        nxt.append((top, col, 1))
        else:
            # vertical col c, rows r..r+L-1 -> horizontal at row r or r+L-1,
            # extending right (cols c..) or left (cols c-L+1..)
            for left in (c, c - L + 1):
                if square_free(r, left):
                    for row in (r, r + L - 1):
                        nxt.append((row, left, 0))
        for s in nxt:
            if s not in dist:
                dist[s] = d + 1
                if s == goal:
                    print(d + 1)
                    return
                q.append(s)

    print("Impossible")


if __name__ == "__main__":
    solve()
