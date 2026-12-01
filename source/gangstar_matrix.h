#ifndef GANGSTAR_MATRIX_H
#define GANGSTAR_MATRIX_H
/* glitch::core::detail::CMatrix4Base<float>::mult34 (ELF 6a3928): 16 floats,
 * column-major, then an "is identity" byte at +64. The engine's version is
 * ~150 scalar VFP instructions and 2.4% of the frame thread while driving
 * (profile 27 Nov 2026). GCC vector types compile to NEON on the Vita and to
 * SSE on the host test. Sums are formed in a fixed order, so a result can
 * differ from the engine's per-element order by rounding (about 1 ulp). */
typedef struct { float m[16]; unsigned char identity; } GangstarMatrix4;
// out = a * b for affine matrices; returns out, as the engine's method does.
GangstarMatrix4 *gangstar_matrix_mult34(const GangstarMatrix4 *a, const GangstarMatrix4 *b, GangstarMatrix4 *out);
#endif
