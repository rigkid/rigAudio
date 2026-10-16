/**
 * @file
 * @brief Time-monotonic cubic volume envelope (CPath-shaped, double frames).
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace rigkit {
namespace audio {

/**
 * @brief One envelope command - same cubic grammar as `CPath`, `x` in file frames.
 * @details `MoveTo` starts the open contour. Each `CubicTo` is P0 (previous
 * on-curve) to P3 (`x`,`y`) with absolute controls (`c1x`,`c1y`) / (`c2x`,`c2y`).
 */
struct GainCmd {
	enum class Type { MoveTo, CubicTo } type = Type::MoveTo;
	double x = 0.0;
	float y = 1.f;
	double c1x = 0.0;
	float c1y = 1.f;
	double c2x = 0.0;
	float c2y = 1.f;

	bool operator==(const GainCmd& o) const {
		return type == o.type && x == o.x && y == o.y && c1x == o.c1x && c1y == o.c1y &&
			   c2x == o.c2x && c2y == o.c2y;
	}
};

inline void seedFlatGainEnv(std::vector<GainCmd>& env, double endFrame) {
	env.clear();
	const double end = std::max(0.0, endFrame);
	GainCmd a;
	a.type = GainCmd::Type::MoveTo;
	a.x = 0.0;
	a.y = 1.f;
	GainCmd b;
	b.type = GainCmd::Type::CubicTo;
	b.x = end;
	b.y = 1.f;
	b.c1x = end / 3.0;
	b.c1y = 1.f;
	b.c2x = end * 2.0 / 3.0;
	b.c2y = 1.f;
	env.push_back(a);
	env.push_back(b);
}

inline void clampGainEnvHandles(std::vector<GainCmd>& env) {
	if (env.size() < 2) {
		return;
	}
	for (size_t i = 1; i < env.size(); ++i) {
		if (env[i].type != GainCmd::Type::CubicTo) {
			continue;
		}
		const double x0 = env[i - 1].x;
		const double x3 = std::max(x0, env[i].x);
		env[i].x = x3;
		env[i].c1x = std::clamp(env[i].c1x, x0, x3);
		env[i].c2x = std::clamp(env[i].c2x, env[i].c1x, x3);
		env[i].y = std::clamp(env[i].y, 0.f, 1.f);
		env[i].c1y = std::clamp(env[i].c1y, 0.f, 1.f);
		env[i].c2y = std::clamp(env[i].c2y, 0.f, 1.f);
		env[i - 1].y = std::clamp(env[i - 1].y, 0.f, 1.f);
	}
}

inline double bezier1(double p0, double p1, double p2, double p3, double t) {
	const double u = 1.0 - t;
	return u * u * u * p0 + 3.0 * u * u * t * p1 + 3.0 * u * t * t * p2 + t * t * t * p3;
}

inline float bezierGainY(const GainCmd& p0, const GainCmd& p3, double t) {
	return static_cast<float>(bezier1(p0.y, p3.c1y, p3.c2y, p3.y, t));
}

inline double solveBezierT(double x0, double x1, double x2, double x3, double x) {
	if (x <= x0) {
		return 0.0;
	}
	if (x >= x3) {
		return 1.0;
	}
	double t = (x3 > x0) ? (x - x0) / (x3 - x0) : 0.0;
	for (int i = 0; i < 10; ++i) {
		const double xt = bezier1(x0, x1, x2, x3, t);
		const double u = 1.0 - t;
		const double dx =
			3.0 * u * u * (x1 - x0) + 6.0 * u * t * (x2 - x1) + 3.0 * t * t * (x3 - x2);
		if (std::abs(dx) < 1e-12) {
			break;
		}
		t = std::clamp(t - (xt - x) / dx, 0.0, 1.0);
		if (std::abs(xt - x) < 1e-6) {
			break;
		}
	}
	return t;
}

/** @brief Gain at `frame`, or 1 when the envelope is empty. */
inline float gainEnvAt(const std::vector<GainCmd>& env, double frame) {
	if (env.size() < 2) {
		return 1.f;
	}
	const GainCmd* prev = nullptr;
	for (size_t i = 0; i < env.size(); ++i) {
		const GainCmd& cmd = env[i];
		if (cmd.type == GainCmd::Type::MoveTo || !prev) {
			prev = &cmd;
			continue;
		}
		if (frame <= cmd.x || i + 1 == env.size()) {
			const double t = solveBezierT(prev->x, cmd.c1x, cmd.c2x, cmd.x, frame);
			return std::clamp(bezierGainY(*prev, cmd, t), 0.f, 1.f);
		}
		prev = &cmd;
	}
	return 1.f;
}

inline const GainCmd* firstOnCurve(const std::vector<GainCmd>& env) {
	return env.empty() ? nullptr : &env.front();
}

inline GainCmd* firstOnCurve(std::vector<GainCmd>& env) {
	return env.empty() ? nullptr : &env.front();
}

inline const GainCmd* lastOnCurve(const std::vector<GainCmd>& env) {
	return env.empty() ? nullptr : &env.back();
}

inline GainCmd* lastOnCurve(std::vector<GainCmd>& env) {
	return env.empty() ? nullptr : &env.back();
}

} // namespace audio
} // namespace rigkit
