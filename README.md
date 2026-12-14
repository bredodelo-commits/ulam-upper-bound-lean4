# Unconditional Upper Density Bounds, Lean 4 Core Certificates, and Structural Anatomy of the Ulam Sequence $U(1,2)$

[[https://github.com/bredodelo-commits/ulam-upper-bound-lean4/actions/workflows/verify.yml/badge.svg?branch=principal]](https://github.com/bredodelo-commits/ulam-upper-bound-lean4/actions/workflows/verify.yml)

Reproducible code, formal Lean 4 Core certificates, and preprints (EN / FR) accompanying our two-front study of the Ulam sequence $U(1,2)$ and Ben Green's Problem 31.

## Highlights & Verified Results

### Front A — Unconditional Upper Banach Density & Formal Verification
- **Quadruple-certified unconditional record** (`[PROVED]` + `[CERTIFIED NUMERICALLY]`):
  $$\overline{d}^*(U(1,2)) \le \frac{73}{303} \approx 0.24092409, \qquad \vert{}U(1,2) \cap [1, X]\vert{} < \frac{73}{303} X \quad (\forall X \ge 121).$$
  This strictly improves upon the previously recorded bound $193/800 = 0.24125$ (`1337isnot1337/solved-conjectures#913`) and is independently verified by four C engines ($M_{\mathrm{eff}} = 4\,844$, $D_{\max} = 1\,320$, $208\,894\,806$ leaves, $51.22\text{ s}$ single-core / $67.58\text{ s}$ work-stealing).
- **Zero-dependency Lean 4 Core formalization** (`UlamReverseExcursion_v3.lean` — `0` Mathlib, `0` `sorry`, `0` `axiom`, `0` `native_decide`):
  - Formally proves the $a \ge 2M$ Reverse Positive Excursion bridge theorem (`ulam_unique_sum_imp_rev_valid`).
  - Embeds four kernel-reducible (`by decide`) certificates: `5/17` ($179$ nodes), `1/4` ($17\,533$ nodes), `70/281` ($46\,012$ nodes), and **`8/33`** ($\approx 0.24242424$, $142\,703$ nodes, $M_{\mathrm{eff}} = 341$, $B = 139$), implying $\vert{}U(1,2) \cap [1,X]\vert{} < \frac{8}{33}X$ for all $X \ge 120$.
- **Exact algorithmic barriers below $73/303$**:
  - Horizon-memory obstruction on exact transposition tables (`[PROVED]`).
  - Bit-variable LP integrality floor at $1/4$ (`[PROVED]`).
  - Exact CP-SAT death thresholds of the next periodic barriers: $P_{1146} = 46/191$ (killed before $U_{1500} = 18\,681$), $P_{843} = 203/843$ (killed before $U_{2000} = 25\,511$), and the hard periodic floor $P_{540} = 130/540 \approx 0.24074074$ with exact unique death threshold **$M^*(P_{540}, \mathrm{full}) = U_{9262} = 122\,704$** ($122\,704 \equiv 124 \pmod{540}$).

### Front B — Structural Anatomy of Ben Green's Problem 31
- **Deep-Core Immunity (Thm 5.C)** & **Gowers $U^2$ Orange Extinction (Thm 6.D v2)** (`[PROVED]`): links the hidden Fourier phase $\alpha \approx 2.5714474985\text{ rad}$ and the $9$-seed deep core $R_9 = \{2, 3, 8, 36, 47, 69, 102, 273, 339\}$ to the contraction $\delta_K \to 0$.
- **Dead-Zone Non-Consecutivity (Thm 11.A)** (`[PROVED]`): proves $\max m = 1$ in $Z_{\mathrm{dead}}(R_9) = [158.00^\circ, 185.33^\circ]$ once boundary oranges avoid $[250.026^\circ, 255^\circ)$, with an explicit $3$-point counterexample proving necessity of the boundary condition.
- **Generalized Maximal Witness (Thm 11.B)** (`[PROVED]` + `[CERTIFIED NUMERICALLY]`): saturates to **$100.0000\%$ deterministic $0$-failure coverage** ($730\,516 / 730\,516$ terms, $0$ silent windows) on $U(1,2) \cap [10^5, 10^7 - 30\,315]$ using only $29$ seeds ($K = 50\,000$).
- **Conditional Lower Density (Thm 12.A)** & **Doeblin Spectral Gap (Thm 12.B)** (`[PROVED]` / `[PROVED on model]`): reduces $\underline{d}(U(1,2)) > 0$ to a Cesàro-$L^1$ bound on silent windows, and proves primitivity, Doeblin minorization, and $\gamma_{\mathcal{A}} > 0$ on the coupled stochastic $R_9$ automaton.
- **Open Gap (Explicitly Scoped)**: proving exponential mixing ($\gamma_{\mathcal{A}} > 0$) on the *deterministic* $U(1,2)$ dynamics without external stochastic noise remains `[OPEN GAP]`.

---

## Quickstart & Independent Verification

### 1. Verify the Lean 4 Core Certificates (Zero Dependencies)
Requires only a standard `lean` (Lean 4) toolchain—no `lake` / Mathlib download needed:
```bash
lean -D maxRecDepth=500000 -D maxHeartbeats=0 lean/UlamReverseExcursion_v3.lean
```
Expected result: exit code `0`, confirming `ulam_bound_5_17`, `ulam_bound_1_4`, `ulam_bound_70_281`, and `ulam_bound_8_33`.

### 2. Re-certify the Unconditional World Record $\overline{d}^*(U(1,2)) \le 73/303$
Generate the exact $U(1,2)$ prefix binary `ulam_1m.bin` (see `.github/workflows/verify.yml`), then compile and run the deterministic transposition-table engine:
```bash
gcc -O3 -march=native src/ulam_v12_tt.c -o ulam_v12_tt
./ulam_v12_tt 4844 73 303 2000 8000 8 256 256 300 32
```

---

## Repository Structure & SHA-256 Checksums

```text
.
├── .github/workflows/verify.yml
├── LICENSE
├── README.md
├── papers/
│   ├── Ulam_BenGreen_Preprint_v2_EN_arXiv.pdf
│   └── Ulam_BenGreen_Preprint_v2_FR.pdf
├── lean/
│   └── UlamReverseExcursion_v3.lean
└── src/
    ├── ulam_reverse_v11_ws.c
    └── ulam_v12_tt.c
```

| File | Size (bytes) | SHA-256 |
| :--- | :---: | :--- |
| `UlamReverseExcursion_v3.lean` | 1,571,803 | `dd4dcde6cdb8c7675db8b3a579554f542b586b335194c5ab2ab4b6adab54024b` |
| `ulam_v12_tt.c` | 17,419 | `f61126c04e7725856d6713fb320c2ef81741db2447669f0abfc493d7e7e41aa7` |
| `ulam_reverse_v11_ws.c` | 13,288 | `7db68ba1dea83d1fd88257ada501a9e9f840e8c041163f8dfc921c0098e63d21` |

---

## Methodology & Transparency Note

This project was directed by `bredodelo-commits` using a structured multi-agent AI research workflow for literature exploration, algorithmic prototyping, and proof drafting. Every mathematical claim is strictly tagged by epistemic status (`[PROVED]`, `[CERTIFIED NUMERICALLY]`, `[PROVED on model]`, `[EMPIRICAL]`, `[OPEN GAP]`), and every computational bound is independently reproducible from the deterministic C and Lean 4 sources in this repository.

## Feedback & Verification Reports

Independent verification runs of `lean/UlamReverseExcursion_v3.lean` (including compilation time and Lean 4 version) or C recertifications of `73/303` are warmly welcome via GitHub Issues or Pull Requests.
