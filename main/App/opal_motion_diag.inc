/* Raw touch fixtures in the 320px portrait, in OPAL_INTERACTION_* order. */
static const struct {
    uint16_t hold_ms, x, y;
    int16_t dy;
} motion_case[] = {
    {96, 151, 42, 0}, {85, 198, 165, 0}, {96, 116, 198, 0}, {96, 207, 202, 0},
    {96, 161, 235, 0}, {96, 84, 123, 0}, {96, 252, 125, 0}, {96, 240, 278, 0},
    {765, 161, 235, 0}, {765, 240, 278, 0}, {765, 252, 125, 0}, {765, 151, 42, 0},
    {140, 160, 259, -143}, {140, 160, 90, 144},
};

enum {
    MOTION_DEMO_CASES = sizeof(motion_case) / sizeof(motion_case[0]),
};
_Static_assert(MOTION_DEMO_CASES == OPAL_INTERACTION_DOWN - OPAL_INTERACTION_CROWN_SMILE + 1,
               "motion fixture list must follow the action table");
_Static_assert(OPAL_PET_HD_INTERACTION_MAX_CELS <= 16, "motion demo holds 16 cel acknowledgements");

static int live_limit(int value, int minimum, int maximum);

static void diag_motion_cancel(void)
{
    if (!s_motion_demo.ready_us) return;
    if (s_motion_demo.started_us) {
        memset(&s_pet.trace, 0, sizeof(s_pet.trace));
        s_pet.captured.valid = false;
        s_interaction_region = OPAL_REGION_NONE;
    }
    memset(&s_motion_demo, 0, sizeof(s_motion_demo));
    ESP_LOGI(TAG, "motion demo: interrupted");
}

static bool diag_motion_start(int64_t now, bool real_input)
{
    if (real_input || s_ui.page != OPAL_UI_IDLE || s_screen_off || s_shutdown_deadline ||
        s_ui.active_io_count || s_ui.power_enabled_mask || s_arm.first_pose ||
        s_touch_demo.next_us || s_motion_demo.ready_us || s_diag_follow_start ||
        s_diag_art_start || s_pet_demo_next || !opal_pet_hd_cache_interactions_ready()) {
        ESP_LOGW(TAG, "motion demo: unavailable");
        return false;
    }
    s_motion_demo.ready_us = now + 450000;
    s_motion_demo.action = OPAL_INTERACTION_CROWN_SMILE;
    ESP_LOGI(TAG, "motion demo: queued");
    return true;
}

static void diag_motion_result(int64_t now, bool pass, bool baked)
{
    const uint8_t action = s_motion_demo.action;
    const uint8_t passed = s_motion_demo.passed + pass;
    ESP_LOGI(TAG, "motion demo: %s %s mode=%s gesture=%u region=%u selected=%u cels=%03x neutral=%u",
             action_names[action], pass ? "PASS" : "FAIL", baked ? "baked" :
             s_motion_demo.live_neutral && !s_motion_demo.cels ? "live" : "none", s_motion_demo.gesture,
             s_motion_demo.region, s_motion_demo.selected, s_motion_demo.cels,
             s_motion_demo.neutral || s_motion_demo.live_neutral);
    memset(&s_motion_demo, 0, sizeof(s_motion_demo));
    if (action < OPAL_INTERACTION_DOWN) {
        s_motion_demo.action = action + 1;
        s_motion_demo.passed = passed;
        s_motion_demo.ready_us = now + 300000;
    } else {
        ESP_LOGI(TAG, "motion demo: complete pass=%u/%u", passed, (unsigned)MOTION_DEMO_CASES);
    }
}

static bool diag_motion_input(int64_t now, bool visible, opal_board_input_t *input)
{
    if (!s_motion_demo.ready_us) return false;
    if (!visible) {
        diag_motion_cancel();
        return false;
    }
    if (now < s_motion_demo.ready_us) return false;
    const unsigned action = s_motion_demo.action;
    const unsigned fixture = action - OPAL_INTERACTION_CROWN_SMILE;
    if (!s_motion_demo.started_us) {
        const bool ready = !s_arm.first_pose && !s_pet.action && !s_pet.trace.strokes &&
                           s_lcd_pet_valid && s_lcd_pet.pet_hd.pixels && !s_lcd_pet.pet_hd.halfway &&
                           s_lcd_pet.pet_hd.pose == OPAL_PET_HD_NEUTRAL &&
                           (action != OPAL_INTERACTION_EYE_AVOID ||
                            (pet_presented_closure(&s_lcd_pet) < LID_NEAR_SHUT &&
                             (!s_live_perf.blink_start_us || now - s_live_perf.blink_start_us >= 700000)));
        if (!ready) {
            if (now - s_motion_demo.ready_us > 2600000) diag_motion_result(now, false, false);
            return false;
        }
        const int width = (int)OPAL_PET_HD_SIZE + live_limit(s_lcd_pet.pet_scale, -20, 12);
        s_motion_demo.x = 230 - width / 2 + live_limit(s_lcd_pet.pet_dx, -24, 24) +
                          motion_case[fixture].x * width / 320;
        s_motion_demo.y = 214 - width / 2 + live_limit(s_lcd_pet.pet_dy, -24, 24) +
                          motion_case[fixture].y * width / 320;
        s_motion_demo.started_us = now;
    }
    const unsigned elapsed = (now - s_motion_demo.started_us) / 1000;
    const unsigned hold = motion_case[fixture].hold_ms;
    const bool down = elapsed < hold;
    const unsigned count = action_clips[action].count;
    const bool baked = count && count <= OPAL_PET_HD_INTERACTION_MAX_CELS &&
                       s_motion_demo.cels == (1U << count) - 1U && s_motion_demo.neutral;
    const bool live = !s_motion_demo.cels && s_motion_demo.live_neutral;
    const bool passed = s_motion_demo.selected == action && (baked || live);
    if (!down && !s_motion_demo.down &&
        (elapsed >= 3800 || (!s_arm.first_pose && passed))) {
        diag_motion_result(now, passed, baked);
        return false;
    }

    input->touch_x = s_motion_demo.x;
    const unsigned travel = hold - 36U;
    const int step = (int)(elapsed < travel ? elapsed : travel);
    input->touch_y = s_motion_demo.y + motion_case[fixture].dy * step / (int)travel;
    input->touch_pressed = down && !s_motion_demo.down;
    input->touch_down = down;
    s_motion_demo.down = down;
    return true;
}

static void diag_motion_presented(int64_t done)
{
    if (!s_motion_demo.started_us || !s_lcd_pet_valid || !s_lcd_pet.pet_hd.pixels) return;
    const unsigned action = s_motion_demo.action;
    const unsigned pose = s_lcd_pet.pet_hd.pose;
    const action_clip_t *clip = &action_clips[action];
    if (s_arm.clip == clip && s_arm.frame < clip->count && pose == action_clip_pose(clip, s_arm.frame))
        s_motion_demo.cels |= 1U << s_arm.frame;
    const bool front = pose == OPAL_PET_HD_NEUTRAL && !s_lcd_pet.pet_hd.halfway;
    if (front && s_arm_resume_us == done) s_motion_demo.neutral = true;

    /* A quick eye response or established pitch turn can legitimately win
     * over scheduling the baked clip. Count only what the LCD has shown. */
    if (action == OPAL_INTERACTION_EYE_AVOID) {
        if (!s_arm.first_pose && s_lcd_pet.pet_motion.tactile &&
            s_live_perf.blink_start_us >= s_motion_demo.started_us &&
            done - s_motion_demo.started_us <= 500000)
            s_motion_demo.live_seen = true;
    } else if (action == OPAL_INTERACTION_UP || action == OPAL_INTERACTION_DOWN) {
        if (pose == (action == OPAL_INTERACTION_UP ? OPAL_PET_HD_LOOK_UP : OPAL_PET_HD_LOOK_DOWN) &&
            !s_lcd_pet.pet_hd.halfway && done - s_motion_demo.started_us <= 650000)
            s_motion_demo.live_seen = true;
    }
    if (s_motion_demo.live_seen && front && !s_arm.first_pose &&
        (action != OPAL_INTERACTION_EYE_AVOID || pet_presented_closure(&s_lcd_pet) <= LID_REARM))
        s_motion_demo.live_neutral = true;
}
