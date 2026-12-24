/* Nur was src/core und det_core brauchen; der Rest kommt aus Math des Browsers. */
#ifndef WEB_MATH_H
#define WEB_MATH_H

float sinf(float x);
float cosf(float x);
float atan2f(float y, float x);
float expf(float x);
float logf(float x);
float log10f(float x);
long lrintf(float x);

#define sqrtf(x)  __builtin_sqrtf(x)
#define fabsf(x)  __builtin_fabsf(x)
#define floorf(x) __builtin_floorf(x)

/**
 * @brief Größerer von zwei Werten.
 *
 * @param[in] a Wert
 * @param[in] b Wert
 * @return Maximum
 */
static inline float fmaxf(float a, float b)
{
	return a > b ? a : b;
}

/**
 * @brief Kleinerer von zwei Werten.
 *
 * @param[in] a Wert
 * @param[in] b Wert
 * @return Minimum
 */
static inline float fminf(float a, float b)
{
	return a < b ? a : b;
}

#endif /* WEB_MATH_H */
