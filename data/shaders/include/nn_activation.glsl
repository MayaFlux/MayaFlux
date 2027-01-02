const float INV_SQRT2 = 0.70710678118654752;

/** GELU by the error function, to 1.5e-7. */
float gelu(float x)
{
    const float z = abs(x) * INV_SQRT2;
    const float t = 1.0 / (1.0 + 0.3275911 * z);
    const float poly = t * (0.254829592 + t * (-0.284496736 + t * (1.421413741 + t * (-1.453152027 + t * 1.061405429))));
    const float tail = 0.5 * poly * exp(-z * z);
    return x * (x >= 0.0 ? 1.0 - tail : tail);
}
