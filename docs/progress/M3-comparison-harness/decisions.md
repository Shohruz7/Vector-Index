# M3a: decisions

| Decision | Why | Alternative rejected |
|---|---|---|
| One subprocess per (library, build) | Isolates memory (1M indexes), lets the two hnswlib builds live in separate environments, makes resume trivial | One long Python process importing everything |
| The harness builds both hnswlib environments itself | "shipped" vs "portable" is then true by construction, and a fresh build on each machine can't SIGILL | Trusting whatever hnswlib wheel is installed |
| Drift check on siftsmall, not SIFT1M | Seconds instead of ~1.5 h, same purpose (ADR 0010 Amendment 2) | Rebuilding a 1M index twice per library |
| Portable hnswlib only at M16/efC200 on arm64 | hnswlib has no ARM SIMD, so both builds are identical there; saves ~2.5 h (Amendment 1) | Full grid for both builds everywhere |
| The merge recomputes recall from the returned ids | A producer can't report a recall its ids don't support; tie-aware recall uses one implementation for every library | Trusting each producer's number |
| "above range" separate from "not reached" | Both refuse to interpolate, but they need different fixes (smaller ef vs a library that can't get there) | One "not reached" label for both |
| Exit 3 (drift flagged) still writes the file | The data is kept and labelled not citable rather than lost; CI accepts it because shared runners are noisy | Failing the run and discarding it |
| Session id = hash of dataset + grid content | Same command resumes; a changed grid starts a new session automatically | Timestamps (no resume) |
| Resume refuses another commit unless `--fresh` | Mixing commits inside one session would make it uncitable | Silently mixing |
| Plots use fixed colours per library plus line style and marker | Identity never relies on colour alone; three of the four colours are low-contrast on white, so ends are labelled and the table carries the numbers | Colour only |
