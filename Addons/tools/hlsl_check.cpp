// SPDX-License-Identifier: GPL-3.0-or-later
// 表达式 → HLSL 翻译的对照测试（GPU 渲染器 R5）：每条表达式在 CPU（Program::number，双精度）和
// 显卡（翻译出的 HLSL，计算着色器，单精度）上各算一遍同一批输入，逐个比较。
// 用法：hlsl_check.exe（需要硬件 D3D11 显卡；没有时报告跳过，返回 0）。
#include "../../App/src/fx/fx_expr.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace openime::fx;

namespace {

struct Case {
    const char* source;
    double tolerance;   // 绝对误差上限（单精度 vs 双精度）
};

// 输入 a、b 各取一批值；表达式覆盖全部运算和可翻译的函数。
const Case cases[] = {
    {"a + b * 2 - 1", 1e-4},
    {"a / b", 1e-3},
    {"a / 0", 0},
    {"-a", 0},
    {"!a", 0},
    {"a % 3", 1e-4},
    {"mod(a, -2.5)", 1e-4},
    {"a ^ 2", 1e-3},
    {"pow(b, 3)", 1e-2},
    {"pow(-2, b)", 1e-2},
    {"a < b", 0}, {"a <= b", 0}, {"a > b", 0}, {"a >= b", 0}, {"a == b", 0}, {"a != b", 0},
    {"a > 0 && b > 0", 0}, {"a > 0 || b > 0", 0},
    {"a > b ? a : b", 0},
    {"sin(a) + cos(b)", 1e-4},
    {"tan(a * 0.3)", 5e-2},   // 极点附近单精度放大误差
    {"sqrt(a)", 1e-4},
    {"exp(a * 0.5)", 1e-2},
    {"log(b)", 1e-4},
    {"abs(a) + floor(b) + ceil(a)", 1e-4},
    {"round(a * 2)", 0},
    {"fract(a)", 1e-4},
    {"atan2(a, b)", 1e-4},
    {"step(0.5, a)", 0},
    {"min(a, b, 1)", 0}, {"max(a, b, -1)", 0},
    {"clamp(a, -1, 2)", 0},
    {"lerp(a, b, 0.25)", 1e-4},
    {"smoothstep(0, 4, a)", 1e-4},
    {"smoothstep(1, 1, a)", 0},
    {"noise(a * 3.7)", 1e-3},
    {"noise(a * 2.1, b * 1.3)", 1e-3},
    {"rand(a)", 0},
    {"rand()", 0},
    {"lcg(abs(a) * 7)", 0},
    {"lcg(abs(b) * 3, 17)", 0},
    {"pick(a, 10, 20, 30)", 0},
    {"pick(floor(a * 3), b, a, 5, 6)", 1e-6},
    {"clamp((a - b * 0.4) / 0.6, 0, 1) * smoothstep(0, 1, fract(a + b))", 1e-3},
};

constexpr std::uint32_t kSeed = 0x1234567u, kIndex = 7, kTrigger = 3;

}  // namespace

int main() {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
            device.GetAddressOf(), nullptr, context.GetAddressOf()))) {
        std::puts("hlsl_check: no hardware D3D11 device, skipped");
        return 0;
    }
    std::vector<float> a_values, b_values;
    for (int i = 0; i < 64; ++i) {
        for (int j = 0; j < 16; ++j) {
            a_values.push_back(static_cast<float>(-8.0 + i * 0.27));
            b_values.push_back(static_cast<float>(-3.0 + j * 0.53));
        }
    }
    const UINT count = static_cast<UINT>(a_values.size());
    int failures = 0, checked = 0;
    for (const auto& c : cases) {
        Scope scope;
        const auto slot_a = scope.variable("a"), slot_b = scope.variable("b");
        const auto compiled = compile(c.source, scope);
        if (!compiled.ok) {
            std::printf("FAIL compile %s: %s\n", c.source, compiled.error.c_str());
            ++failures;
            continue;
        }
        std::string body, result;
        if (!compiled.program.to_hlsl([&](std::uint16_t slot) {
                return slot == slot_a ? std::string("in_a") : slot == slot_b ? std::string("in_b") : std::string("0.0");
            }, "t", body, result)) {
            std::printf("FAIL translate %s\n", c.source);
            ++failures;
            continue;
        }
        std::string source = std::string(hlsl_prelude()) + R"(
static const uint fx_seed = )" + std::to_string(kSeed) + "u, fx_index = " + std::to_string(kIndex) + "u, fx_trigger = "
            + std::to_string(kTrigger) + R"(u;
StructuredBuffer<float2> inputs : register(t0);
RWStructuredBuffer<float> outputs : register(u0);
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    float in_a = inputs[id.x].x, in_b = inputs[id.x].y;
)" + body + "    outputs[id.x] = " + result + ";\n}\n";
        ComPtr<ID3DBlob> code, errors;
        if (FAILED(D3DCompile(source.data(), source.size(), "check", nullptr, nullptr, "main", "cs_5_0", 0, 0,
                code.GetAddressOf(), errors.GetAddressOf()))) {
            std::printf("FAIL hlsl %s: %s\n", c.source, errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
            ++failures;
            continue;
        }
        ComPtr<ID3D11ComputeShader> shader;
        device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, shader.GetAddressOf());
        std::vector<float> packed;
        for (UINT i = 0; i < count; ++i) packed.push_back(a_values[i]), packed.push_back(b_values[i]);
        D3D11_BUFFER_DESC in_desc{count * 8, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0,
            D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 8};
        D3D11_SUBRESOURCE_DATA in_data{packed.data(), 0, 0};
        ComPtr<ID3D11Buffer> in_buffer, out_buffer, staging;
        device->CreateBuffer(&in_desc, &in_data, in_buffer.GetAddressOf());
        D3D11_BUFFER_DESC out_desc{count * 4, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0,
            D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4};
        device->CreateBuffer(&out_desc, nullptr, out_buffer.GetAddressOf());
        D3D11_BUFFER_DESC staging_desc{count * 4, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0};
        device->CreateBuffer(&staging_desc, nullptr, staging.GetAddressOf());
        ComPtr<ID3D11ShaderResourceView> in_view;
        ComPtr<ID3D11UnorderedAccessView> out_view;
        device->CreateShaderResourceView(in_buffer.Get(), nullptr, in_view.GetAddressOf());
        device->CreateUnorderedAccessView(out_buffer.Get(), nullptr, out_view.GetAddressOf());
        context->CSSetShader(shader.Get(), nullptr, 0);
        ID3D11ShaderResourceView* views[] = {in_view.Get()};
        ID3D11UnorderedAccessView* uavs[] = {out_view.Get()};
        context->CSSetShaderResources(0, 1, views);
        context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
        context->Dispatch((count + 63) / 64, 1, 1);
        context->CopyResource(staging.Get(), out_buffer.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
        const float* gpu = static_cast<const float*>(mapped.pData);
        int bad = 0;
        double worst = 0;
        for (UINT i = 0; i < count; ++i) {
            std::vector<Value> slots(scope.slot_count());
            slots[slot_a] = Value::number(a_values[i]);
            slots[slot_b] = Value::number(b_values[i]);
            Frame frame;
            frame.slots = slots.data();
            frame.seed = kSeed;
            frame.index = kIndex;
            frame.trigger = kTrigger;
            const double cpu = compiled.program.number(frame);
            const double diff = std::abs(cpu - gpu[i]);
            // 绝对误差，或大数时的相对误差
            const double allowed = c.tolerance + 1e-5 * std::abs(cpu);
            worst = std::max(worst, diff);
            if (diff > allowed) {
                if (bad < 3)
                    std::printf("  %s: a=%g b=%g cpu=%.9g gpu=%.9g\n", c.source, a_values[i], b_values[i], cpu, gpu[i]);
                ++bad;
            }
            ++checked;
        }
        context->Unmap(staging.Get(), 0);
        if (bad) {
            std::printf("FAIL %s: %d / %u over tolerance (worst %.3g)\n", c.source, bad, count, worst);
            std::printf("%s    => %s\n", body.c_str(), result.c_str());
            ++failures;
        }
    }
    std::printf("hlsl_check: %zu expressions, %d values, %d failures\n", sizeof(cases) / sizeof(cases[0]), checked, failures);
    return failures ? 1 : 0;
}
