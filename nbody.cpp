/**
 * @file nbody.cpp
 * @author Dario Loi
 * @brief n-body problem simulation
 * @date 2024-11-04
 *
 * @copyright MIT License
 *
 * @example nbody.cpp
 */

#include "glad.h"
#include "staplegl.hpp"

#include <GLFW/glfw3.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <glm/glm.hpp>
#include <glm/vec2.hpp>
#include <iostream>
#include <random>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "external/assets/screen_quad.h"

// #define CENTER_ATTRACTOR

constexpr float GRAVITY_CONSTANT = 1e-2F;
constexpr float BODY_MASS = 2.5e4F;
constexpr float TIME_STEP = 1 / 120.0F;
constexpr float SIM_BOUNDARY = 100.0F;
constexpr float SOFTENING = 4.0F; // eps^2
constexpr double MAX_FRAME_TIME = 0.25; // cap after stalls
constexpr uint32_t MAX_POINTS = 1024;

// fade time constant of the trails, in seconds
constexpr float TRAIL_TAU = 1.5F;

// light per second, scaled by frame time
constexpr float BODY_INTENSITY = 2.0F;

// speed at which emission is 1x
constexpr float SPEED_REF = 60.0F;

// head brightness, not accumulated into trails
constexpr float HEAD_INTENSITY = 0.5F;

void processInput(GLFWwindow* window);

// OpenGL debug callback
void GLAPIENTRY
MessageCallback(GLenum source [[maybe_unused]],
    GLenum type,
    GLuint id [[maybe_unused]],
    GLenum severity,
    GLsizei length [[maybe_unused]],
    const GLchar* message,
    const void* userParam [[maybe_unused]])
{

    // skip non-errors
    if (severity == GL_DEBUG_SEVERITY_NOTIFICATION || type == GL_DEBUG_TYPE_PERFORMANCE || type == GL_DEBUG_TYPE_OTHER) {
        return;
    }

    fprintf(stderr, "GL CALLBACK: %s type = 0x%x, severity = 0x%x,\nmessage = %s\n", // NOLINT
        (type == GL_DEBUG_TYPE_ERROR ? "** GL ERROR **" : ""),
        type, severity, message);

    // print location of error
    fprintf(stderr, "source = 0x%x, id = %u\n", source, id); // NOLINT
}

// initial size, grown by fit_window_to_monitor
constexpr int32_t SCR_WIDTH = 640;
constexpr int32_t SCR_HEIGHT = 360;

// fraction of the monitor work area the initial window may cover
constexpr float WINDOW_FILL = 0.8F;

// Wayland reports the work area in pixels: divide by the window's real scale
static void fit_window_to_monitor(GLFWwindow* window)
{
    GLFWmonitor* monitor = glfwGetPrimaryMonitor();
    if (monitor == nullptr) {
        return;
    }

    int wa_x = 0;
    int wa_y = 0;
    int wa_w = 0;
    int wa_h = 0;
    glfwGetMonitorWorkarea(monitor, &wa_x, &wa_y, &wa_w, &wa_h);
    if (wa_w <= 0 || wa_h <= 0) {
        return;
    }

    float avail_w = static_cast<float>(wa_w);
    float avail_h = static_cast<float>(wa_h);

#if GLFW_VERSION_MAJOR > 3 || (GLFW_VERSION_MAJOR == 3 && GLFW_VERSION_MINOR >= 4)
    if (glfwGetPlatform() == GLFW_PLATFORM_WAYLAND) {
        int win_w = 0;
        int win_h = 0;
        int fb_w = 0;
        int fb_h = 0;
        // scale is known only after the compositor configures the window
        for (int i = 0; i < 20; ++i) {
            glfwGetWindowSize(window, &win_w, &win_h);
            glfwGetFramebufferSize(window, &fb_w, &fb_h);
            if (win_w > 0 && fb_w != win_w) {
                break;
            }
            glfwWaitEventsTimeout(0.01);
        }
        if (win_w > 0 && fb_w > 0) {
            const float scale = static_cast<float>(fb_w) / static_cast<float>(win_w);
            avail_w /= scale;
            avail_h /= scale;
        }
    }
#endif

    const float max_w = avail_w * WINDOW_FILL;
    const float max_h = avail_h * WINDOW_FILL;
    const float width = std::min(max_w, max_h * 16.0F / 9.0F);
    const float height = width * 9.0F / 16.0F;

    glfwSetWindowSize(window, static_cast<int>(width), static_cast<int>(height));
}

struct simulation {
    std::vector<glm::vec2> p;
    std::vector<glm::vec2> v;
    std::vector<glm::vec2> a;
    std::vector<glm::vec2> a_prev;
    std::vector<float> m;

    // SoA scratch for the force loop
    std::vector<float> px;
    std::vector<float> py;
    std::vector<float> gm; // GRAVITY_CONSTANT * m
};

static_assert(SOFTENING > 0.0F, "force loop relies on a zero self-interaction");

static void compute_accelerations(simulation& sim)
{
    const auto n = static_cast<int64_t>(sim.p.size());

#pragma omp simd
    for (int64_t j = 0; j < n; ++j) {
        sim.px[j] = sim.p[j].x;
        sim.py[j] = sim.p[j].y;
        sim.gm[j] = GRAVITY_CONSTANT * sim.m[j];
    }

    const float* const px = sim.px.data();
    const float* const py = sim.py.data();
    const float* const gm = sim.gm.data();

#pragma omp parallel for
    for (int64_t i = 0; i < n; ++i) {
        const glm::vec2 pi = sim.p[i];
        float ax = 0.0F;
        float ay = 0.0F;

#pragma omp simd reduction(+ : ax, ay)
        for (int64_t j = 0; j < n; ++j) {
            const float dx = px[j] - pi.x;
            const float dy = py[j] - pi.y;
            const float d2 = dx * dx + dy * dy + SOFTENING;
            const float s = gm[j] / (d2 * std::sqrt(d2));

            ax += dx * s;
            ay += dy * s;
        }

        glm::vec2 acc { ax, ay };

#ifdef CENTER_ATTRACTOR
        // slight constant-magnitude pull towards the center
        const float len = glm::length(pi);
        if (len > 0.0F) {
            acc += (-pi / len) * TIME_STEP;
        }
#endif

        sim.a[i] = acc;
    }
}

// velocity Verlet
static void step_simulation(simulation& sim, float dt)
{
    const auto n = static_cast<int64_t>(sim.p.size());

#pragma omp parallel for simd
    for (int64_t i = 0; i < n; ++i) {
        sim.p[i] += sim.v[i] * dt + sim.a[i] * (0.5F * dt * dt);
    }

    std::swap(sim.a, sim.a_prev);

    compute_accelerations(sim);

#pragma omp parallel for simd
    for (int64_t i = 0; i < n; ++i) {
        sim.v[i] += (sim.a_prev[i] + sim.a[i]) * (0.5F * dt);
    }
}

static auto parse_points(std::string_view arg, uint32_t& out) -> bool
{
    const char* const first = arg.data();
    const char* const last = arg.data() + arg.size(); // NOLINT
    auto [ptr, ec] = std::from_chars(first, last, out);
    return ec == std::errc {} && ptr == last;
}

// GL objects live here so they die before glfwTerminate
static void run(GLFWwindow* window, uint32_t N_POINTS)
{
    // antialiasing and other nice things
    glEnable(GL_MULTISAMPLE);
    // additive
    glBlendFunc(GL_SRC_ALPHA, GL_ONE);
    glPointSize(24.0F / (1.0F + std::log10(static_cast<float>(N_POINTS))));

    staplegl::shader_program basic { "nbody_shader", "./shaders/nbody_shader.glsl" };
    staplegl::shader_program smooth_texture { "smooth_texture", "./shaders/smooth_texture.glsl" };
    staplegl::shader_program passthrough { "passthrough_shader",
        "./shaders/passthrough_shader.glsl" };

    // float, so the per-frame fade is not quantized away
    const staplegl::texture_color trail_color {
        .internal_format = GL_RGBA32F, .format = GL_RGBA, .datatype = GL_FLOAT
    };
    const staplegl::texture_filter trail_filter {
        .min_filter = GL_LINEAR, .mag_filter = GL_LINEAR, .clamping = GL_CLAMP_TO_EDGE
    };

    int fb_width = 0;
    int fb_height = 0;
    glfwGetFramebufferSize(window, &fb_width, &fb_height);
    fb_width = std::max(fb_width, 1);
    fb_height = std::max(fb_height, 1);

    staplegl::texture_2d last_frame {
        {}, staplegl::resolution { fb_width, fb_height }, trail_color, trail_filter
    };
    staplegl::texture_2d this_frame {
        {}, staplegl::resolution { fb_width, fb_height }, trail_color, trail_filter
    };

    smooth_texture.bind();
    smooth_texture.upload_uniform1i("u_last_frame", 0);
    passthrough.bind();
    passthrough.upload_uniform1i("u_tex", 0);

    using namespace staplegl::shader_data_type;

    staplegl::vertex_buffer_layout const layout_pos {
        { u_type::vec2, "aPos" }
    };

    staplegl::vertex_buffer_layout const layout_col {
        { u_type::vec3, "aCol" }
    };

    staplegl::vertex_buffer_layout const screen_quad_layout {
        { u_type::vec3, "aPos" },
        { u_type::vec2, "aUv" }
    };

    staplegl::vertex_buffer screen_quad_vtx(
        { quadVertices, STAPLEGL_QUAD_VERTICES });

    staplegl::vertex_array screen_quad_vao {};

    screen_quad_vtx.set_layout(screen_quad_layout);
    screen_quad_vao.add_vertex_buffer(std::move(screen_quad_vtx));

    staplegl::framebuffer post_fbo {};

    const auto clear_trails = [&]() {
        post_fbo.bind();
        staplegl::framebuffer::set_viewport({ fb_width, fb_height });
        glClearColor(0.0F, 0.0F, 0.0F, 0.0F);
        for (auto* tex : { &last_frame, &this_frame }) {
            post_fbo.set_texture(*tex);
            glClear(GL_COLOR_BUFFER_BIT);
        }
        staplegl::framebuffer::unbind();
    };
    clear_trails();

    const auto upload_aspect = [&]() {
        basic.bind();
        basic.upload_uniform1f("uAspect", static_cast<float>(fb_height) / static_cast<float>(fb_width));
    };

    basic.bind();
    basic.upload_uniform1f("uScale", SIM_BOUNDARY);
    upload_aspect();

    simulation sim {
        .p = std::vector<glm::vec2>(N_POINTS),
        .v = std::vector<glm::vec2>(N_POINTS, glm::vec2 { 0.0F }),
        .a = std::vector<glm::vec2>(N_POINTS, glm::vec2 { 0.0F }),
        .a_prev = std::vector<glm::vec2>(N_POINTS, glm::vec2 { 0.0F }),
        .m = std::vector<float>(N_POINTS),
        .px = std::vector<float>(N_POINTS),
        .py = std::vector<float>(N_POINTS),
        .gm = std::vector<float>(N_POINTS),
    };

    std::vector<glm::vec3> colors(N_POINTS);

    const float spread = std::sqrt(SIM_BOUNDARY) * std::max(1.0F, std::log10(static_cast<float>(N_POINTS)));
    auto dist = std::normal_distribution<float>(0.0F, spread);
    auto mass_dist = std::normal_distribution<float>(BODY_MASS, std::sqrt(BODY_MASS));
    auto col_dist = std::uniform_real_distribution<float>(0.0F, 1.0F);
    auto rng = std::mt19937_64(std::random_device {}());

    for (uint32_t i = 0; i < N_POINTS; ++i) {
        sim.p[i] = { dist(rng), dist(rng) };
        sim.m[i] = mass_dist(rng);
        // random hue, full saturation
        const glm::vec3 k = glm::mod(glm::vec3 { 5.0F, 3.0F, 1.0F } + col_dist(rng) * 6.0F, 6.0F);
        colors[i] = 1.0F - glm::clamp(glm::min(k, 4.0F - k), 0.0F, 1.0F);
    }

    compute_accelerations(sim);

    static_assert(sizeof(glm::vec2) == 2 * sizeof(float));
    static_assert(sizeof(glm::vec3) == 3 * sizeof(float));

    staplegl::vertex_buffer VBO_pos({ reinterpret_cast<const float*>(sim.p.data()), // NOLINT
                                        N_POINTS * 2 },
        layout_pos,
        staplegl::driver_draw_hint::STREAM_DRAW);

    staplegl::vertex_buffer VBO_color(
        { reinterpret_cast<const float*>(colors.data()), N_POINTS * 3 }, // NOLINT
        layout_col,
        staplegl::driver_draw_hint::STATIC_DRAW);

    staplegl::vertex_buffer_layout const layout_vel {
        { u_type::vec2, "aVel" }
    };

    staplegl::vertex_buffer VBO_vel({ reinterpret_cast<const float*>(sim.v.data()), // NOLINT
                                        N_POINTS * 2 },
        layout_vel,
        staplegl::driver_draw_hint::STREAM_DRAW);

    staplegl::vertex_array VAO;

    auto pos_buffer = VAO.add_vertex_buffer(std::move(VBO_pos));
    VAO.add_vertex_buffer(std::move(VBO_color));
    auto vel_buffer = VAO.add_vertex_buffer(std::move(VBO_vel));

    basic.bind();
    basic.upload_uniform1f("uSpeedRef", SPEED_REF);

    auto lastTime = glfwGetTime();
    auto acc = 0.0;

    while (glfwWindowShouldClose(window) == 0) {
        processInput(window);

        int new_w = 0;
        int new_h = 0;
        glfwGetFramebufferSize(window, &new_w, &new_h);
        if (new_w > 0 && new_h > 0 && (new_w != fb_width || new_h != fb_height)) {
            fb_width = new_w;
            fb_height = new_h;
            last_frame.set_data({}, { fb_width, fb_height }, trail_color);
            this_frame.set_data({}, { fb_width, fb_height }, trail_color);
            clear_trails();
            upload_aspect();
        }

        auto timeNow = glfwGetTime();
        auto deltaTime = std::min(timeNow - lastTime, MAX_FRAME_TIME);
        lastTime = timeNow;

        acc += deltaTime;

        // STEP PHYSICAL SIMULATION

        while (acc >= TIME_STEP) {
            step_simulation(sim, TIME_STEP);
            acc -= TIME_STEP;
        }

        // RENDER

        post_fbo.bind();
        staplegl::framebuffer::set_viewport({ fb_width, fb_height });

        // fade last frame into this one
        glDisable(GL_BLEND);
        post_fbo.set_texture(this_frame);
        last_frame.set_unit(0);

        smooth_texture.bind();
        smooth_texture.upload_uniform1f("u_time_delta", static_cast<float>(deltaTime));
        smooth_texture.upload_uniform1f("u_tau", TRAIL_TAU);

        screen_quad_vao.bind();
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

        // trails
        glEnable(GL_BLEND);
        VAO.bind();
        basic.bind();
        basic.upload_uniform1f("uIntensity", BODY_INTENSITY * static_cast<float>(deltaTime));

        pos_buffer->set_data(
            { reinterpret_cast<const float*>(sim.p.data()), N_POINTS * 2 }); // NOLINT
        vel_buffer->set_data(
            { reinterpret_cast<const float*>(sim.v.data()), N_POINTS * 2 }); // NOLINT

        glDrawArrays(GL_POINTS, 0, static_cast<GLsizei>(N_POINTS));

        // present
        glDisable(GL_BLEND);
        staplegl::framebuffer::unbind();
        staplegl::framebuffer::set_viewport({ fb_width, fb_height });
        glClearColor(0.0F, 0.0F, 0.0F, 1.0F);
        glClear(GL_COLOR_BUFFER_BIT);

        passthrough.bind();
        this_frame.set_unit(0);
        screen_quad_vao.bind();
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

        // heads
        glEnable(GL_BLEND);
        VAO.bind();
        basic.bind();
        basic.upload_uniform1f("uIntensity", HEAD_INTENSITY);
        glDrawArrays(GL_POINTS, 0, static_cast<GLsizei>(N_POINTS));

        std::swap(last_frame, this_frame);

        glfwSwapBuffers(window);
        glfwPollEvents();
    }
}

auto main(int argc, char* argv[]) -> int
{
    if (argc != 2) {
        std::cerr << "Usage:\n"
                  << argv[0] << " <N_POINTS>" << std::endl; // NOLINT
        return EXIT_FAILURE;
    }

    uint32_t N_POINTS = 0;
    if (!parse_points(argv[1], N_POINTS) || N_POINTS == 0) { // NOLINT
        std::cerr << "Invalid number of points, expected a positive integer" << std::endl;
        return EXIT_FAILURE;
    }

    if (N_POINTS > MAX_POINTS) {
        std::cerr << "Too many points, simulation is O(n^2) and will blow up :(" << std::endl;
        return EXIT_FAILURE;
    }

    // glfw: initialize and configure
    // ------------------------------
    if (glfwInit() == GLFW_FALSE) {
        std::cerr << "Failed to initialize GLFW" << std::endl;
        return EXIT_FAILURE;
    }

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_SAMPLES, 4); // MSAA

#ifdef __APPLE__
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);
#endif

    // glfw window creation
    // --------------------
    GLFWwindow* window = glfwCreateWindow(SCR_WIDTH, SCR_HEIGHT, "N-Body Problem Simulator", nullptr, nullptr);
    if (window == nullptr) {
        std::cerr << "Failed to create GLFW window (OpenGL 4.3 required)" << std::endl;
        glfwTerminate();
        return EXIT_FAILURE;
    }
    fit_window_to_monitor(window);
    glfwMakeContextCurrent(window);
    glfwSwapInterval(0);

    // glad: load all OpenGL function pointers
    // ---------------------------------------
    if (gladLoadGLLoader(reinterpret_cast<GLADloadproc>(glfwGetProcAddress)) == 0) { // NOLINT (reinterpret-cast)
        std::cerr << "Failed to initialize GLAD" << std::endl;
        glfwDestroyWindow(window);
        glfwTerminate();
        return EXIT_FAILURE;
    }

    if (GLAD_GL_VERSION_4_3 != 0) {
        glEnable(GL_DEBUG_OUTPUT);
        glDebugMessageCallback(MessageCallback, nullptr);
#ifdef STAPLEGL_DEBUG
        glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
#endif // STAPLEGL_DEBUG
    }

    run(window, N_POINTS);

    glfwDestroyWindow(window);
    glfwTerminate();
    return EXIT_SUCCESS;
}

void processInput(GLFWwindow* window)
{
    if (glfwGetKey(window, GLFW_KEY_ESCAPE) == GLFW_PRESS) {
        glfwSetWindowShouldClose(window, 1);
    }
}
