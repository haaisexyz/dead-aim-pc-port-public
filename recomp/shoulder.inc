/* USA SLUS-20669. The world view, collision queries and skinned player use the
   original gameplay structures. Apply the camera before its inverse is built
   and modify the player matrices immediately before the world mesh is drawn. */
int g_shoulder_aim = 1;   // the shoulder camera is the default (config camera_ombro=0: the game's fixed cameras)

enum {
    SHOULDER_VIEW = 0x2DB880,
    SHOULDER_SHOT_STATE = 0x2D05D0,
    PLAYER_SKIN_MATRICES = 0x292200,
    SHOULDER_AIM_X = 320,
    SHOULDER_AIM_Y = 208
};

static float guest_float(uint32_t addr) { float v; uint32_t n=rd32(addr); memcpy(&v,&n,4); return v; }
static void guest_write_float(uint32_t addr,float v) { uint32_t n; memcpy(&n,&v,4); wr32(addr,n); }
static uint32_t shoulder_player;
static unsigned long shoulder_input_frame;
static float shoulder_yaw, shoulder_pitch;
// Coherent camera sample for the GS thread. Never write a virtual tick to EE memory.
static struct { unsigned long tick; float v[8]; } live_camera;
static unsigned char live_lock;
int shoulder_view_read(float out[8], unsigned long tick) {
    if(__atomic_test_and_set(&live_lock,__ATOMIC_ACQUIRE)) return 0;
    int valid=live_camera.tick && tick-live_camera.tick<=2;
    if(valid) memcpy(out,live_camera.v,sizeof live_camera.v);
    __atomic_clear(&live_lock,__ATOMIC_RELEASE);
    return valid;
}
static void shoulder_view_publish(float side,float boom) {
    static int enabled=-1;
    if(enabled<0) enabled=getenv("RDA_LIVE_VIEW") && atoi(getenv("RDA_LIVE_VIEW"))==1;
    if(!enabled) return;
    // 22FB6C -> 108B10. Projected Z = A + B / distance.
    float zn=guest_float(SHOULDER_VIEW+212), zf=guest_float(SHOULDER_VIEW+216);
    float n=guest_float(SHOULDER_VIEW+220), f=guest_float(SHOULDER_VIEW+224);
    float d=guest_float(SHOULDER_VIEW+200);
    float fx=d*guest_float(SHOULDER_VIEW+204),fy=d*guest_float(SHOULDER_VIEW+208);
    if(!(fx>0 && fy>0 && n>0 && f>n && zn!=zf)) return;
    float a=(n*zf-f*zn)/(f-n),b=f*n*(zf-zn)/(f-n);
    float v[8]={fx,fy,a,b,-side,boom,sinf(shoulder_pitch),cosf(shoulder_pitch)};
    if(__atomic_test_and_set(&live_lock,__ATOMIC_ACQUIRE)) return;
    live_camera.tick=g_vsync_count;
    memcpy(live_camera.v,v,sizeof v);
    __atomic_clear(&live_lock,__ATOMIC_RELEASE);
    if(getenv("RDA_CAM_LOG") && g_vsync_count%120==0)
        fprintf(stderr,"[lens] %.2f %.2f A=%f B=%f pivot=%.2f %.2f\n",fx,fy,a,b,-side,boom);
}

enum {
    PLAYER_MOVE_MODE = 5216,
    PLAYER_MOVE_MODE_TIMER = 5224,
    PLAYER_LATERAL_SPEED = 5232,
    PLAYER_FORWARD_SPEED = 5252,
    PLAYER_PARALLEL_WALK = 3,
    PLAYER_OBJECTIVE_SPEED = 0x2AD6A8,
    GAME_STEP_SECONDS = 0x295260
};

static struct { uint32_t player, original; } parallel_walk;
static struct {
    uint32_t player;
    unsigned long frame;
    float movement_yaw, pose_yaw, walk_scale, combat_lean, turn_rate;
    int backward;
    float vel_x, vel_z;          // aiming: velocity in camera space (x right, z forward), world units per frame
    float legs_yaw;              // aiming diagonals: the legs turned toward the step (radians, + = right)
    float draw_yaw;
    float speed;                 // how far Bruce really moved in the last game frame (clip sync)
    float last_x, last_z; unsigned long last_frame;
} locomotion;

// Combat movement while aiming, in world units per game frame. The game's clips were made for their own
// speeds (measured with the feet planted: walk 0.62, side-step 0.245, backpedal 0.27 per frame); the port
// moves Bruce at these speeds and plays each clip at speed / its natural speed (clip_clock below), so the
// planted foot stays put. Diagonals play the walk or backpedal clip with the legs turned 45 degrees.
enum { AIM_DIAGONAL_DEG = 45 };
static const float AIM_V_FWD = 0.40f, AIM_V_SIDE = 0.32f, AIM_V_BACK = 0.25f, AIM_V_DIAG_FWD = 0.36f, AIM_V_DIAG_BACK = 0.25f;
static float clip_natural(uint32_t clip)
{
    switch (clip) {
    // Fongling, rifle set. Speeds measured from the planted ankle in root space.
    case 2804512: return 0.58f;
    case 2804576: case 2804584: return 0.255f;
    case 2804520: return 0.265f;
    case 2803072: case 2804064: return 0.62f;  // walk, including the aiming walk
    case 2803136: case 2803144:
    case 2804136: case 2804144: return 0.245f; // combat side-steps
    case 2803080: case 2804072: return 0.27f;  // backpedal
    }
    return 0;                                // idle, run, turns, actions: played as the game plays them
}

static void shoulder_parallel_mode(uint32_t p, int wants_strafe, int preserve_momentum)
{
    if (parallel_walk.player && parallel_walk.player != p) parallel_walk.player = 0;
    const uint32_t mode = rd32(p + PLAYER_MOVE_MODE);
    if (wants_strafe && !parallel_walk.player) {
        parallel_walk.player = p;
        parallel_walk.original = mode;
    }
    if (!parallel_walk.player) return;
    if (wants_strafe || (preserve_momentum && fabsf(guest_float(p + PLAYER_LATERAL_SPEED)) > 0.001f)) {
        wr32(p + PLAYER_MOVE_MODE, PLAYER_PARALLEL_WALK);
        wr32(p + PLAYER_MOVE_MODE_TIMER, 0);
    } else {
        if (mode == PLAYER_PARALLEL_WALK) wr32(p + PLAYER_MOVE_MODE, parallel_walk.original);
        wr32(p + PLAYER_MOVE_MODE_TIMER, 0);
        parallel_walk.player = 0;
    }
}

static void shoulder_strafe_step(uint32_t p, uint32_t step)
{
    const unsigned mode = rd32(p+5208);
    if (!shoulder_has_control || p != shoulder_player || g_vsync_count-shoulder_input_frame > 3) return;
    if (locomotion.player != p || g_vsync_count-locomotion.frame > 3) {
        memset(&locomotion,0,sizeof locomotion);
        locomotion.player = p;
        locomotion.walk_scale = 1.10f;
    }
    locomotion.frame = g_vsync_count;
    const float dx = guest_float(step), dz = guest_float(step+8);
    const float dt = guest_float(GAME_STEP_SECONDS);
    const float forward = guest_float(p + PLAYER_FORWARD_SPEED);
    const uint32_t commands = rd32(p+4876);
    float lean_target = 0;
    // (player + 7440 is the game's stair/slope probe, 0x1D9574: f_00238D18 along the actor's yaw. It used to turn
    // the modern step off; on a staircase it flips every frame, so S (and A/D) alternated a step down and a step up:
    // Bruce stuck in place and his body snapping back to the camera. The rotation stays on over stairs now.)
    if (mode == 0 && !girando && !(commands & (CMD_MENU | CMD_MAPA))) {
        locomotion.draw_yaw=locomotion.legs_yaw=0;
        // Modern controls: every WASD direction (S included) drives the game's forward
        // walk/run clip, turned toward the camera-relative input direction. S turns
        // Bruce toward the camera instead of playing the slow backpedal clip.
        if (shoulder_strafe_dir || shoulder_walk_dir) {
            locomotion.backward = 0;
            const float turn = shoulder_stick_m > 0 ? atan2f(shoulder_stick_x, shoulder_stick_z) : atan2f((float)shoulder_strafe_dir, (float)shoulder_walk_dir);
            locomotion.movement_yaw = remainderf(shoulder_yaw-guest_float(p+5332)+turn, 6.28318531f);
        } else if (commands & (CMD_FRENTE | CMD_TRAS) || dx*dx+dz*dz < 0.0004f) {
            locomotion.movement_yaw = 0;
            locomotion.backward = 0;
        }
        const float turn = remainderf(locomotion.movement_yaw-locomotion.pose_yaw, 6.28318531f);
        // Ease the visible turn independently of collision and controller response.
        const float target=fmaxf(-0.30f,fminf(0.30f,turn*0.42f));
        locomotion.turn_rate += (target-locomotion.turn_rate)*0.56f;
        if (fabsf(turn)<0.002f || fabsf(locomotion.turn_rate)>fabsf(turn))
            locomotion.turn_rate=turn;
        locomotion.pose_yaw = remainderf(locomotion.pose_yaw+locomotion.turn_rate,6.28318531f);
        const float back_cap = -guest_float(p+PLAYER_FORWARD_SPEED+4);
        const float walk_cap = guest_float(p+PLAYER_FORWARD_SPEED+8);
        // left stick: the tilt sets the speed (a quarter tilt walks slowly; the clip follows the real speed)
        const float tilt = shoulder_stick_m > 0 && (shoulder_strafe_dir || shoulder_walk_dir) ? fmaxf(0.25f, shoulder_stick_m) : 1;
        const float pace = (locomotion.backward && back_cap > 1 ? walk_cap/back_cap : 1) * tilt;
        if (pace != 1 || locomotion.movement_yaw != 0) {
            const float s = sinf(locomotion.movement_yaw), c = cosf(locomotion.movement_yaw);
            guest_write_float(step,(dx*c+dz*s)*pace);
            guest_write_float(step+8,(dz*c-dx*s)*pace);
        }
        if (forward >= guest_float(p+PLAYER_FORWARD_SPEED+8)*0.9f && forward > 1 && dt > 0) {
            const float scale = sqrtf(dx*dx+dz*dz)/(forward*dt);
            if (scale > 0.70f && scale < 1.45f) locomotion.walk_scale += (scale-locomotion.walk_scale)*0.05f;
        }
    } else {
        if (mode==2 && locomotion.pose_yaw!=0) locomotion.draw_yaw=locomotion.pose_yaw;
        if (mode!=2) locomotion.draw_yaw=0;
        locomotion.turn_rate = locomotion.movement_yaw = locomotion.pose_yaw = 0;
        locomotion.backward = 0;
        float legs_target = 0;
        if (mode == 1 && !rd32(p+7440) && dt > 0) {
            // Aiming: 8 directions with their own speeds, eased in and out (momentum on direction changes
            // too), in camera space. The game picks the clip from the commands mods.c sends: forward or
            // back (also for the diagonals, with the legs turned) or the side-step (sideways only).
            const int sx = shoulder_strafe_dir, sz = shoulder_walk_dir;
            float tx = 0, tz = 0;
            if (sx || sz) {
                const float v = !sz ? AIM_V_SIDE : sz > 0 ? (sx ? AIM_V_DIAG_FWD : AIM_V_FWD) : (sx ? AIM_V_DIAG_BACK : AIM_V_BACK);
                const float n = hypotf((float)sx, (float)sz);
                tx = sx / n * v; tz = sz / n * v;
                if (shoulder_stick_m > 0) { const float k = fmaxf(0.25f, shoulder_stick_m) * v; tx = shoulder_stick_x * k; tz = shoulder_stick_z * k; }
                if (sx && sz) legs_target = (sz > 0 ? sx : -sx) * (AIM_DIAGONAL_DEG * 3.14159265f / 180.0f);
            }
            const float frames = dt * 60.0f;
            const float k = 1.0f - powf((tx || tz) ? 0.84f : 0.76f, frames);   // speed up over ~1/4 s, stop a bit quicker
            locomotion.vel_x += (tx - locomotion.vel_x) * k;
            locomotion.vel_z += (tz - locomotion.vel_z) * k;
            if (!(tx || tz) && hypotf(locomotion.vel_x, locomotion.vel_z) < 0.004f) locomotion.vel_x = locomotion.vel_z = 0;
            if (locomotion.vel_x || locomotion.vel_z) {
                const float s = sinf(shoulder_yaw), c = cosf(shoulder_yaw);
                const float x = locomotion.vel_x * frames, z = locomotion.vel_z * frames;
                guest_write_float(step, c*x + s*z);
                guest_write_float(step+8, c*z - s*x);
            }
            lean_target = fmaxf(-1, fminf(1, locomotion.vel_x / AIM_V_SIDE));
        } else locomotion.vel_x = locomotion.vel_z = 0;
        locomotion.legs_yaw += (legs_target - locomotion.legs_yaw) * 0.16f;
        if (fabsf(locomotion.legs_yaw) < 0.002f && legs_target == 0) locomotion.legs_yaw = 0;
    }
    {   // how far Bruce really moved last frame (after collisions): the clips advance by it
        const float x = guest_float(p+80), z = guest_float(p+88);
        const unsigned long gap = g_vsync_count - locomotion.last_frame;
        if (locomotion.last_frame && gap >= 1 && gap <= 3) locomotion.speed = hypotf(x - locomotion.last_x, z - locomotion.last_z) / (float)gap;
        else locomotion.speed = 0;
        locomotion.last_x = x; locomotion.last_z = z; locomotion.last_frame = g_vsync_count;
    }
    locomotion.combat_lean += (lean_target-locomotion.combat_lean)*0.22f;
    static int log = -1;
    if (log < 0) log = getenv("RDA_STRAFE_LOG") != NULL;
    if (log && (shoulder_strafe_dir || (commands & CMD_DIRECOES) || g_vsync_count % 30 == 0)) {
        fprintf(stderr, "[strafe] %lu mode=%u input=%d position=(%.4f,%.4f) yaw=%.5f movement=(%.4f,%.4f) parallel=%u speeds=(%.4f,%.4f) max=(%.4f,%.4f) clip=%u pose=%.3f dt=%.6f longitudinal=%d lean=%.3f\n",
            g_vsync_count, mode, shoulder_strafe_dir, guest_float(p+80), guest_float(p+88),
            shoulder_yaw, guest_float(step), guest_float(step+8), rd32(p+PLAYER_MOVE_MODE),
            guest_float(p+PLAYER_LATERAL_SPEED), guest_float(p+PLAYER_FORWARD_SPEED),
            guest_float(p+PLAYER_LATERAL_SPEED+8), guest_float(p+PLAYER_FORWARD_SPEED+8), rd32(p+5012), locomotion.pose_yaw, dt,
            shoulder_walk_dir, locomotion.combat_lean);
    }
}
static void shoulder_motion(Ctx* c)
{
    const uint32_t p=c->r[4].uw;
    if (c->r[31].uw!=0x21D490 || p!=g_jogador || !ok_end(p) ||
        !shoulder_has_control || g_vsync_count-g_pc_em_jogo_vs>3) return;
    const unsigned mode=rd32(p+5208);
    const uint32_t commands = rd32(p+4876);
    const int free_move = mode == 1 && !girando && !g_guardar &&
                          !(commands & (CMD_MENU | CMD_MAPA)) && !rd32(p+7440);
    shoulder_parallel_mode(p, free_move && shoulder_strafe_dir && !shoulder_walk_dir,   // side-step only straight sideways
                           free_move && !(commands & (CMD_ESQ | CMD_DIR)));
    if (mode>3) return;
    const float actor_yaw=guest_float(p+100);
    // Free camera: the view only turns with the mouse/right stick. It is put behind Bruce again only when the
    // game itself moved him: a new player object (another room), a new scene, or after a pause (cutscene, door,
    // event) at the end of which he faces somewhere else. A hitch, the inventory or a menu keep the view where it was.
    {
        static uint32_t scene_seen;
        const uint32_t scene=rd32(0x2DE130+60);
        const int gap=g_vsync_count-shoulder_input_frame>8;
        const int game_turned=gap && fabsf(remainderf(actor_yaw-shoulder_yaw,6.28318531f))>0.05f;
        if (shoulder_player!=p || scene!=scene_seen || game_turned) {
            shoulder_player=p;
            shoulder_yaw=actor_yaw;
            shoulder_pitch=0.06f;
        }
        scene_seen=scene;
    }
    const unsigned long step=g_vsync_count-shoulder_input_frame;
    shoulder_input_frame=g_vsync_count;
    int dx=__atomic_exchange_n(&g_pc_mdx,0,__ATOMIC_ACQ_REL);
    {   // test: RDA_GIRO=v1,v2,counts turns the view like a mouse moving `counts` per frame between VSyncs v1 and v2
        static int on=-1; static unsigned long g1,g2; static int gd;
        if (on<0) { const char* e=getenv("RDA_GIRO"); on=e && sscanf(e,"%lu,%lu,%d",&g1,&g2,&gd)==3; }
        if (on && g_vsync_count>=g1 && g_vsync_count<g2) dx+=((g_vsync_count-g1)/240)&1 ? -gd : gd;
    }
    const int dy=__atomic_exchange_n(&g_pc_mdy,0,__ATOMIC_ACQ_REL);
    extern volatile int g_host_rx, g_host_ry;
    float rx=(g_host_rx-128)/127.0f, ry=(g_host_ry-128)/127.0f;
    rx = fabsf(rx)>0.10f ? copysignf((fabsf(rx)-0.10f)/0.90f,rx) : 0;
    ry = fabsf(ry)>0.10f ? copysignf((fabsf(ry)-0.10f)/0.90f,ry) : 0;
    const float sensitivity=0.0024f*g_mira_sens*g_mouse_sens_pc;
    const float duration=(float)(step>3 ? 1 : step);
    extern float g_stick_sens; extern int g_stick_inv;   // the right stick's own speed and invert (rda.ini stick_sens=, stick_inverter_y=)
    const float delta_pitch=dy*sensitivity*(g_mouse_inv_pc?-1:1)+ry*0.022f*g_stick_sens*(g_stick_inv?-1:1)*duration;
    const float delta_yaw=dx*sensitivity+rx*0.028f*g_stick_sens*duration;
    const int turning=(g_mod_cmd&(CMD_ESQ|CMD_DIR))!=0 && rd32(p+PLAYER_MOVE_MODE)!=PLAYER_PARALLEL_WALK;
    const int steer_actor=mode!=0 || (g_mouse_girar && !girando);
    if (turning && steer_actor) shoulder_yaw=actor_yaw;
    shoulder_yaw=remainderf(shoulder_yaw+delta_yaw,6.28318531f);
    shoulder_pitch=fminf(0.67f,fmaxf(-0.67f,shoulder_pitch+delta_pitch));
    { static int lg=-1; if (lg<0) lg=getenv("RDA_STICK_LOG")!=NULL;
      if (lg && (rx||ry) && g_vsync_count%10==0) fprintf(stderr,"[stickR] v%lu rx %.2f ry %.2f yaw %.3f pitch %.3f\n",g_vsync_count,rx,ry,shoulder_yaw,shoulder_pitch); }
    if (steer_actor && (!turning || delta_yaw)) {
        guest_write_float(p+100,shoulder_yaw);
        guest_write_float(p+148,shoulder_yaw);
        guest_write_float(p+5332,shoulder_yaw);
        guest_write_float(p+5272,0);
    }
}
void f_0022DDC4(Ctx* c);
void f_0022DD68(Ctx* c);
// Two of the game's ray queries share one 96-byte request (origin, direction, w = 1, range at +32, hit
// distance at +40, layer mask at +80): f_0022DDC4 tests layers 0x3 (walls and the shot geometry) and
// f_0022DD68 layer 0x8, the boundaries that stop actors walking (counters, tables, beds: what Bruce
// collides with in f_001E3350). The camera needs both; the aim ray only the first.
static float shoulder_trace_with(Ctx* c, void (*query_fn)(Ctx*), const float origin[3], const float direction[3], float limit);
static float shoulder_trace(Ctx* c, const float origin[3], const float direction[3], float limit)
{
    return shoulder_trace_with(c,f_0022DDC4,origin,direction,limit);
}
static float shoulder_trace_with(Ctx* c, void (*query_fn)(Ctx*), const float origin[3], const float direction[3], float limit)
{
    uint32_t scratch=(c->r[29].uw-96u)&~15u;
    if (!ok_end(scratch) || scratch<0x110000) return limit;
    Ctx query=*c;
    query.r[29].d=scratch;
    query.r[4].d=scratch;
    query.r[31].d=0;
    for (unsigned i=0;i<96;i+=4) wr32(scratch+i,0);
    for (int i=0;i<3;++i) {
        guest_write_float(scratch+4*i,origin[i]);
        guest_write_float(scratch+16+4*i,direction[i]);
    }
    guest_write_float(scratch+12,1.0f);
    guest_write_float(scratch+32,limit);
    query_fn(&query);
    float hit=guest_float(scratch+40);
    if (query.r[2].uw && isfinite(hit) && hit>=0.0f && hit<=limit) return hit;
    return limit;
}
typedef struct { float x, y, z; } RigVector;
typedef struct { RigVector x, y, z, t; } RigTransform;
enum { BRUCE_JOINTS = 35, FONGLING_JOINTS = 37 };
typedef struct {
    int count, hips, torso, neck, head, legs, weapon;
    int r_skin, r_shoulder, r_elbow, r_wrist, l_skin, l_shoulder, l_elbow, l_wrist;
    float world_scale;
} RigLayout;
static const RigLayout bruce_rig = {
    .count=BRUCE_JOINTS, .hips=1, .torso=2, .neck=3, .head=4, .legs=26, .weapon=13,
    .r_skin=8, .r_shoulder=9, .r_elbow=10, .r_wrist=12,
    .l_skin=15, .l_shoulder=17, .l_elbow=18, .l_wrist=19,
    .world_scale=260.02319f,
};
static const RigLayout fongling_rig = {
    .count=FONGLING_JOINTS, .hips=12, .torso=13, .neck=14, .head=15, .legs=1, .weapon=34,
    .r_skin=36, .r_shoulder=31, .r_elbow=32, .r_wrist=33,
    .l_skin=29, .l_shoulder=25, .l_elbow=26, .l_wrist=27,
    .world_scale=274.4186f,
};
typedef struct {
    RigVector bind[FONGLING_JOINTS];
    RigTransform world[FONGLING_JOINTS];
    int parent[FONGLING_JOINTS], count;
    const RigLayout *layout;
} PlayerRig;

static RigVector rv(float x,float y,float z) { return (RigVector){x,y,z}; }
static RigVector rv_add(RigVector a,RigVector b) { return rv(a.x+b.x,a.y+b.y,a.z+b.z); }
static RigVector rv_scale(RigVector a,float s) { return rv(a.x*s,a.y*s,a.z*s); }
static RigVector rv_sub(RigVector a,RigVector b) { return rv_add(a,rv_scale(b,-1)); }
static float rv_dot(RigVector a,RigVector b) { return a.x*b.x+a.y*b.y+a.z*b.z; }
static RigVector rv_cross(RigVector a,RigVector b) { return rv(a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x); }
static float rv_length(RigVector a) { return sqrtf(rv_dot(a,a)); }
static RigVector rv_unit(RigVector a) {
    float l=rv_length(a);
    return l>0.0001f ? rv_scale(a,1/l) : rv(0,0,0);
}
static RigVector rig_vector(uint32_t p) {
    return rv(guest_float(p),guest_float(p+4),guest_float(p+8));
}
static void rig_write(uint32_t p,RigVector v) {
    guest_write_float(p,v.x); guest_write_float(p+4,v.y); guest_write_float(p+8,v.z);
}
static RigVector r_transform(RigTransform m,RigVector v) {
    return rv_add(rv_add(rv_scale(m.x,v.x),rv_scale(m.y,v.y)),rv_scale(m.z,v.z));
}
static RigVector r_point(RigTransform m,RigVector v) { return rv_add(m.t,r_transform(m,v)); }
static RigVector r_rotate(RigVector v,RigVector axis,float s,float c) {
    return rv_add(rv_add(rv_scale(v,c),rv_scale(rv_cross(axis,v),s)),rv_scale(axis,rv_dot(axis,v)*(1-c)));
}

static RigVector shoulder_target, shoulder_muzzle, shoulder_camera_ray;
static unsigned long shoulder_muzzle_frame, shoulder_target_frame, shoulder_recoil_frame;
static uint32_t shoulder_shot_player, shoulder_shot_weapon;
static float shoulder_rifle_burst;
enum { WEAPON_SHOTGUN = 1, WEAPON_MAGNUM = 4, WEAPON_GRENADE = 5, WEAPON_ASSAULT = 6, WEAPON_PARTICLE = 7 };
static int shoulder_fongling(void) { return rd32(0x002DE16C)==0x002DE0BC; }
static unsigned shoulder_weapon(void) {
    const uint32_t inventory=rd32(0x002DE16C);
    return ok_end(inventory+20) ? rd32(inventory+20) : 99;
}
static int shoulder_target_hit;
typedef struct {
    RigVector start, direction;
    float range, distance;
    uint64_t scene;
    unsigned long frame;
} ShoulderCast;
static ShoulderCast shoulder_boom_cast, shoulder_edge_casts[4], shoulder_reticle_cast;
static uint64_t shoulder_laser_pair;
uint64_t mod_shoulder_laser(void) {
    return __atomic_load_n(&shoulder_laser_pair,__ATOMIC_RELAXED);
}
static void shoulder_laser_clear(void) {
    __atomic_store_n(&shoulder_laser_pair,0,__ATOMIC_RELAXED);
}
static void shoulder_expire_laser(unsigned long now) {
    if (g_shoulder_aim && (now-shoulder_muzzle_frame>3 || now-g_pc_em_jogo_vs>3))
        shoulder_laser_clear();
}
static RigVector view_right(void) {
    const uint32_t v=0x2DB980;
    return rv(guest_float(v),guest_float(v+16),guest_float(v+32));
}
static RigVector view_down(void) {
    const uint32_t v=0x2DB980;
    return rv(guest_float(v+4),guest_float(v+20),guest_float(v+36));
}
static RigVector view_forward(void) {
    const uint32_t v=0x2DB980;
    return rv(guest_float(v+8),guest_float(v+24),guest_float(v+40));
}
static int shoulder_is_aiming(void) {
    return g_shoulder_aim && ok_end(g_jogador) && rd32(g_jogador+5208)==1 &&
           rd32(g_jogador+5212)==8 && g_vsync_count-g_pc_em_jogo_vs<=3;
}
static float shoulder_cast(Ctx *c,RigVector start,RigVector dir,float range) {
    const float p[3]={start.x,start.y,start.z}, d[3]={dir.x,dir.y,dir.z};
    return shoulder_trace(c,p,d,range);
}
static float shoulder_cast_body(Ctx *c,RigVector start,RigVector dir,float range) {
    const float p[3]={start.x,start.y,start.z}, d[3]={dir.x,dir.y,dir.z};
    return shoulder_trace_with(c,f_0022DD68,p,d,range);
}
/* 0x2DE16C only identifies the active inventory. Invalidate the rays
   when crossing rooms with the same character as well. */
static uint64_t shoulder_scene_key(void)
{
    return ((uint64_t)rd32(0x2DE16C)<<32) | ((rd32(0x2D0568)&65535u)<<16) | (rd32(0x2D056C)&65535u);
}
static float shoulder_cached_cast(Ctx *c,ShoulderCast *cache,RigVector start,RigVector dir,
                                  float range,unsigned max_age,int body) {
    // Refresh stationary rays periodically so doors and scene changes can affect them.
    const uint64_t scene=shoulder_scene_key();
    if (cache->frame && g_vsync_count-cache->frame<max_age && cache->scene==scene && cache->range==range &&
        memcmp(&cache->start,&start,sizeof start)==0 && memcmp(&cache->direction,&dir,sizeof dir)==0)
        return cache->distance;
    const float distance=body ? shoulder_cast_body(c,start,dir,range) : shoulder_cast(c,start,dir,range);
    *cache=(ShoulderCast){start,dir,range,distance,scene,g_vsync_count};
    return distance;
}
static void shoulder_view_row(uint32_t view, unsigned row, RigVector axis, RigVector origin)
{
    view+=4*row;
    guest_write_float(view,axis.x);
    guest_write_float(view+16,axis.y);
    guest_write_float(view+32,axis.z);
    guest_write_float(view+48,-rv_dot(axis,origin));
}

// Camera options (F1, rda.ini): field of view of the shoulder camera in vertical degrees (0 = the game's own),
// and whether the boom also pulls in for furniture behind Bruce (off: only walls move the camera).
int g_cam_fov = 0, g_cam_moveis = 0;
// The game's projection distance is at view+200 (screen x = 320 + u*sx*d/z, y = 240 + v*sy*d/z, sx at +204,
// sy at +208); 0x22FCB4 builds the clip volume from it right after this hook, so the culling follows. The game
// only writes it when its camera changes: the value found there that is not the port's own is the game's.
static float shoulder_fov_base;
static void shoulder_fov(int on)
{
    static uint32_t mine;   // the bits the port last wrote there (0: none)
    const uint32_t a=SHOULDER_VIEW+200, now=rd32(a);
    if (!mine || now!=mine) shoulder_fov_base=guest_float(a);
    const float base=shoulder_fov_base, sy=guest_float(SHOULDER_VIEW+208);
    float want=base;
    if (on && g_cam_fov>=30 && g_cam_fov<=120 && base>0.001f && base<1000.0f && sy>1.0f && sy<100000.0f)
        want=240.0f/(sy*tanf(g_cam_fov*(3.14159265f/360.0f)));
    if (want==base) {
        if (mine && now==mine) guest_write_float(a,base);   // option off or camera handed back: the game's value
        mine=0;
        return;
    }
    guest_write_float(a,want);
    mine=rd32(a);
}
// Draw distance: view+544 is the far distance the clip volume is built with (400 in the ship). The game's fixed
// cameras never look that far; the shoulder camera looks down whole corridors, and past 400 units the level was
// cut off and the background showed through as a flat block. The far distance is raised while the shoulder camera
// is in use (and handed back with the camera), as the field of view above. RDA_CAM_LONGE = factor (test).
static void shoulder_far(int on)
{
    static uint32_t mine; static float base; static float factor=-1;
    if (factor<0) { const char* e=getenv("RDA_CAM_LONGE"); factor=e ? (float)atof(e) : 4.0f; if (!(factor>=0.1f && factor<=50)) factor=1; }
    const uint32_t a=SHOULDER_VIEW+544, now=rd32(a);
    if (!mine || now!=mine) base=guest_float(a);
    const float want=on && base>1.0f && base<5000.0f ? base*factor : base;
    if (want==base) { if (mine && now==mine) guest_write_float(a,base); mine=0; return; }
    guest_write_float(a,want);
    mine=rd32(a);
}
float mod_cam_fov_base(void)   // the game's own vertical field of view in degrees (0: not known yet)
{
    const float d=shoulder_fov_base, sy=guest_float(SHOULDER_VIEW+208);
    return d>0.001f && sy>1.0f ? 2.0f*atanf(240.0f/(sy*d))*(180.0f/3.14159265f) : 0;
}

#include "shoulder_distance.h"
static void shoulder_camera(Ctx *c)
{
    const uint32_t player=g_jogador;
    if (c->r[31].uw!=0x21D8F8 || c->r[4].uw!=SHOULDER_VIEW ||
        !shoulder_has_control || !ok_end(player) || shoulder_player!=player || g_vsync_count-shoulder_input_frame>3 ||
        g_vsync_count-g_pc_em_jogo_vs>3) { if (c->r[4].uw==SHOULDER_VIEW) { shoulder_fov(0); shoulder_far(0); } return; }
    // Aim transition: the game's aim counter (+5212) climbs 0..8 in eight frames. Shaped with smoothstep, the
    // camera leaves and settles gently while the move still takes exactly as long as the game's raise.
    const float lin=fminf(1,rd32(player+5212)/8.0f);
    const float blend=lin*lin*(3-2*lin);
    const float sy=sinf(shoulder_yaw), cy=cosf(shoulder_yaw);
    const float sp=sinf(shoulder_pitch), cp=cosf(shoulder_pitch);
    const RigVector right=rv(cy,0,-sy);
    const RigVector forward=rv(sy*cp,sp,cy*cp);
    const RigVector down=rv_cross(forward,right);
    const RigVector pivot=rv_add(rig_vector(player+80),rv(0,-15.5f+0.7f*blend,0));
    const RigVector boom=rv_sub(rv_scale(right,7.0f-blend),rv_scale(forward,24.0f-10.0f*blend));
    const float range=rv_length(boom);
    const RigVector dir=rv_scale(boom,1/range);
    // Collision as a small sphere: the centre ray plus four rays offset by the camera's radius across the
    // view, so the lens cannot slip past a corner or a door frame beside the centre line. The boom shortens
    // at once when something gets in the way (never a frame inside a wall) and grows back with an easing
    // (about a quarter of a second), so leaving a corridor or a doorway does not jerk the view.
    static const float RADIUS=1.4f, MARGIN=0.9f;
    float hit=shoulder_cached_cast(c,&shoulder_boom_cast,pivot,dir,range,4,0);
    const RigVector up=rv_scale(down,-1);
    const RigVector off[4]={rv_scale(right,RADIUS),rv_scale(right,-RADIUS),rv_scale(up,RADIUS),rv_scale(up,-RADIUS)};
    // The four edge rays take turns, two per frame (left/right, then up/down); the other pair's last hit is
    // kept, as a distance along the boom. The centre ray still runs every frame, so a wall straight behind is
    // never missed, and an edge is at most a frame late, well inside the margin. (Each ray runs the game's own
    // collision query; eight a frame while aiming cost up to 1.4 ms in the Lounge, more in big rooms.)
    static float edge_hit[4]={1e9f,1e9f,1e9f,1e9f}; static unsigned long edge_frame;
    static uint64_t last_scene;
    const uint64_t current_scene=shoulder_scene_key();
    static uint32_t last_player;
    const int changed_scene=last_scene!=current_scene || last_player!=player;
    last_player=player;
    last_scene=current_scene;
    if (changed_scene || g_vsync_count-edge_frame>2) for (int i=0;i<4;++i) edge_hit[i]=1e9f;   // a cut: no stale hits
    edge_frame=g_vsync_count;
    for (int i=0;i<4;++i) {
        if (i/2==(g_vsync_count&1) || edge_hit[i]>1e8f)
            edge_hit[i]=shoulder_cached_cast(c,&shoulder_edge_casts[i],rv_add(pivot,off[i]),dir,range,4,0);
        // A miss returns the old ray length. It is not an obstacle when
        // the boom grows on the intervening tick (leaving aim).
        if (edge_hit[i]<shoulder_edge_casts[i].range) hit=fminf(hit,edge_hit[i]);
    }
    float want=hit<range ? fmaxf(0,hit-MARGIN) : range;
    // Furniture: counters, tables, beds and crates are not in the wall layers above. They are in the
    // walking boundaries (layer 0x8), which stand near the floor only, so they are probed at shin height
    // under the boom, straight back along its horizontal direction (three rays across the camera's width).
    // The camera then stays on Bruce's side of anything he cannot walk through, instead of hanging over a
    // counter top that fills the bottom of the picture. Pressed right against one, it keeps a
    // 10-unit minimum boom (closer, Bruce leaves the picture), slightly over the obstacle's edge.
    const RigVector flat=rv(dir.x,0,dir.z);
    const float flat_len=rv_length(flat);
    float body_hit=range, body_edge=1e9f;
    if (g_cam_moveis && flat_len>0.2f) {
        static const float BODY_MIN=10.0f;
        const RigVector fdir=rv_scale(flat,1/flat_len), shin=rv_add(pivot,rv(0,12.5f,0));
        const RigVector across=rv_scale(right,RADIUS);
        // centre every frame, the two sides in turn (as the edge rays above)
        static float side_hit[2]={1e9f,1e9f}; static unsigned long side_frame;
        if (changed_scene || g_vsync_count-side_frame>2) side_hit[0]=side_hit[1]=1e9f;
        side_frame=g_vsync_count;
        /* Layer 8 is the walking boundary. Reuse only bit-identical
           stationary queries, refreshing the centre every second tick. */
        static ShoulderCast body_cast[3];
        float h=shoulder_cached_cast(c,&body_cast[2],shin,fdir,range*flat_len,2,1);
        for (int k=0;k<2;++k) {
            if (k==(int)(g_vsync_count&1) || side_hit[k]>1e8f) {
                RigVector start=k ? rv_sub(shin,across) : rv_add(shin,across);
                side_hit[k]=shoulder_cached_cast(c,&body_cast[k],start,fdir,range*flat_len,4,1);
            }
            if (side_hit[k]<body_cast[k].range) h=fminf(h,side_hit[k]);
        }
        if (h<range*flat_len) {
            body_edge=(h-MARGIN)/flat_len;
            body_hit=fmaxf(BODY_MIN,body_edge);
            want=fminf(want,body_hit);
        }
    }
    static ShoulderDistance boom_state;
    const float distance=shoulder_distance(&boom_state,g_vsync_count,changed_scene,range,want);
    {   static int lg=-1; if (lg<0) lg=getenv("RDA_CAM_LOG")!=NULL;
        if (lg) { const RigVector e=rv_add(pivot,rv_scale(dir,distance));
                  fprintf(stderr,"[camera] v%lu blend %.2f range %.2f hit %.2f dist %.2f pivot %.1f %.1f %.1f below %.2f\n",
                        g_vsync_count,blend,range,hit,distance,pivot.x,pivot.y,pivot.z,shoulder_cast(c,e,rv(0,1,0),40.0f));
                  fprintf(stderr,"[camera] furniture limit %.2f edge %.2f fov d %.3f sx %.3f sy %.3f%c",body_hit,body_edge,
                          guest_float(SHOULDER_VIEW+200),guest_float(SHOULDER_VIEW+204),guest_float(SHOULDER_VIEW+208),10); } }
    // Free camera: the view looks exactly where the mouse put it; only the distance changes (walls behind).
    const RigVector eye=rv_add(pivot,rv_scale(dir,distance));
    const RigVector look=forward, look_down=down;
    shoulder_fov(1);
    shoulder_far(1);
    const uint32_t view=SHOULDER_VIEW+256;
    shoulder_view_row(view,0,right,eye);
    shoulder_view_row(view,1,look_down,eye);
    shoulder_view_row(view,2,look,eye);
    shoulder_view_publish((7.f-blend)*distance/range,(24.f-10.f*blend)*distance/range);
}
static void shoulder_calc_target(Ctx *c) {
    const uint32_t camera=SHOULDER_VIEW;
    const RigVector eye=rig_vector(camera+464);
    const float y_focal=guest_float(camera+208);
    const float view_depth=guest_float(camera+200);
    if (!(y_focal > 0.1f && view_depth > 0.1f)) return;
    {   static int lg=-1; if (lg<0) lg=getenv("RDA_CAM_LOG")!=NULL;
        if (lg) { fprintf(stderr,"[camera] target v%lu d %.4f |",g_vsync_count,view_depth);
                  for (int o=176;o<256;o+=4) fprintf(stderr," %d:%g",o,guest_float(camera+o));
                  for (int o=512;o<600;o+=4) fprintf(stderr," %d:%g",o,guest_float(camera+o));
                  fprintf(stderr,"\n"); } }
    const RigVector ray=rv_add(rv_scale(view_down(),(SHOULDER_AIM_Y-240.0f)/y_focal),rv_scale(view_forward(),view_depth));
    shoulder_camera_ray=rv_unit(ray);
    // Leave stick input on the shoulder camera and keep the game's reticle and shot vector in sync.
    const uint32_t shot=c->r[4].uw;
    wr32(shot+856,SHOULDER_AIM_X);
    wr32(shot+860,SHOULDER_AIM_Y);
    rig_write(shot+864,ray);
    wr32(shot+876,0);
    c->r[8].d=0;
    // The aim ray is the dearest of the port's ray queries (500 units through the whole room: 1-2 ms in the
    // Lounge, several in big rooms, which with the camera rays made the logic frame miss its VSync while
    // aiming). It only places the laser's end, so it is cast again when the view turned more than about a
    // third of a degree, the eye moved more than half a unit, or every fourth frame; in between the last hit
    // distance is used along the current ray.
    float distance;
    {
        ShoulderCast *k=&shoulder_reticle_cast;
        const uint64_t scene=shoulder_scene_key();
        const RigVector moved=rv_sub(eye,k->start);
        const unsigned long age=g_vsync_count-k->frame;
        if (k->frame && k->scene==scene && k->range==500.0f &&
            (age<2 || (age<4 && rv_dot(moved,moved)<0.25f && rv_dot(k->direction,shoulder_camera_ray)>0.99998f)))
            distance=k->distance;
        else {
            distance=shoulder_cast(c,eye,shoulder_camera_ray,500.0f);   // (a 150-unit ray cost the same)
            *k=(ShoulderCast){eye,shoulder_camera_ray,500.0f,distance,scene,g_vsync_count};
        }
    }
    shoulder_target_hit=distance<499.99f;
    shoulder_target=rv_add(eye,rv_scale(shoulder_camera_ray,distance));
    shoulder_target_frame=g_vsync_count;
}
static int shoulder_pixel(RigVector p,int *x,int *y) {
    const uint32_t v=0x2DB980, camera=0x2DB880;
    const float z=rv_dot(view_forward(),p)+guest_float(v+56);
    if (!(z>0.2f)) return 0;
    const float u=rv_dot(view_right(),p)+guest_float(v+48);
    const float t=rv_dot(view_down(),p)+guest_float(v+52);
    const float ref=guest_float(camera+200);
    const float px=320+u*guest_float(camera+204)*ref/z;
    const float py=240+t*guest_float(camera+208)*ref/z;
    if (!(px>-580 && px<1460 && py>-580 && py<1460)) return 0;
    *x=(int)lroundf(px)+580;
    *y=(int)lroundf(py)+580;
    return 1;
}
static void shoulder_calc_laser(RigVector muzzle,RigVector bore,int recoiling) {
    shoulder_laser_clear();
    if (!shoulder_is_aiming() || g_vsync_count-shoulder_target_frame>1) return;
    RigVector end=shoulder_target;
    if (recoiling) end=rv_add(muzzle,rv_scale(bore,rv_length(rv_sub(end,muzzle))));
    int sx,sy,ex,ey;
    if (!shoulder_pixel(muzzle,&sx,&sy) || !shoulder_pixel(end,&ex,&ey)) return;
    uint64_t packed=(uint64_t)sx | ((uint64_t)sy<<11) | ((uint64_t)ex<<22) | ((uint64_t)ey<<33);
    if (shoulder_target_hit && !recoiling) packed|=UINT64_C(1)<<62;
    __atomic_store_n(&shoulder_laser_pair,packed | (UINT64_C(1)<<63),__ATOMIC_RELAXED);
}

static int shoulder_shot_pixels(Ctx *c) {
    if (c->r[4].uw!=SHOULDER_SHOT_STATE || !shoulder_is_aiming()) return 0;
    c->f[12]=SHOULDER_AIM_X;
    c->f[13]=SHOULDER_AIM_Y;
    return 1;
}

static void shoulder_primary_shot(Ctx *c) {
    const uint32_t caller=c->r[31].uw;
    if ((caller==0x227DB8 || caller==0x227EE4) && shoulder_shot_pixels(c))
        c->f[14]=0;  // The lead shot follows the reticle, including shots during sustained fire.
}

static void shoulder_extra_pellets(Ctx *c) {
    if (c->r[31].uw==0x227E08) shoulder_shot_pixels(c);   // Preserve native pellet dispersion.
}

static void shoulder_note_shot(Ctx *c) {
    const uint32_t caller=c->r[31].uw;
    // The ammo-consumption event marks a firing frame for Fongling's hitscan and projectile weapons.
    // Bruce's launcher also uses it because its aiming ray runs even while the trigger is idle.
    if ((caller==0x22085C || caller==0x227DC0 || caller==0x227EEC) &&
        c->r[4].uw==SHOULDER_SHOT_STATE && shoulder_is_aiming()) {
        const unsigned weapon=shoulder_weapon();
        const int uses_trigger=weapon==WEAPON_GRENADE || shoulder_fongling();
        if (uses_trigger ? caller==0x22085C : caller!=0x22085C) return;
        const unsigned long elapsed=g_vsync_count-shoulder_recoil_frame;
        if (weapon==WEAPON_ASSAULT && shoulder_shot_weapon==weapon && shoulder_shot_player==g_jogador)
            shoulder_rifle_burst=fminf(1,0.30f+shoulder_rifle_burst*fmaxf(0,1-elapsed/22.0f));
        else shoulder_rifle_burst=0.30f;
        shoulder_recoil_frame=g_vsync_count;
        shoulder_shot_player=g_jogador;
        shoulder_shot_weapon=weapon;
    }
}


static RigVector r_joint(const PlayerRig *rig,int joint) {
    return r_point(rig->world[joint],rig->bind[joint]);
}
static int r_inherits(const PlayerRig *rig,int joint,int ancestor) {
    while (joint>ancestor) joint=rig->parent[joint];
    return joint==ancestor;
}
static void r_rotate_branch(PlayerRig *rig,int joint,RigVector axis,float angle) {
    const float s=sinf(angle), c=cosf(angle);
    const RigVector pivot=r_joint(rig,joint);
    for (int i=joint;i<rig->count;++i) {
        if (!r_inherits(rig,i,joint)) continue;
        RigTransform *m=&rig->world[i];
        m->x=r_rotate(m->x,axis,s,c);
        m->y=r_rotate(m->y,axis,s,c);
        m->z=r_rotate(m->z,axis,s,c);
        m->t=rv_add(pivot,r_rotate(rv_sub(m->t,pivot),axis,s,c));
    }
}
static void r_turn_branch(PlayerRig *rig,int joint,RigVector current,RigVector desired,float weight) {
    const RigVector a=rv_unit(current), b=rv_unit(desired);
    const RigVector axis=rv_cross(a,b);
    const float n=rv_length(axis);
    if(n<0.0001f) return;
    r_rotate_branch(rig,joint,rv_scale(axis,1/n),atan2f(n,rv_dot(a,b))*weight);
}

static RigVector r_across(RigVector v,RigVector axis) {
    return rv_unit(rv_sub(v,rv_scale(axis,rv_dot(v,axis))));
}

static float r_ease(float t) {
    t=fminf(1,fmaxf(0,t));
    return t*t*(3-2*t);
}

static RigVector r_mix(RigVector a,RigVector b,float t) {
    return rv_add(a,rv_scale(rv_sub(b,a),t));
}

static RigTransform r_grip_frame(RigVector forward,float roll) {
    const RigVector down=r_across(rv(0,1,0),forward);
    const RigVector right=rv_cross(down,forward);
    const RigVector rolled_down=rv_unit(rv_add(down,rv_scale(right,roll)));
    return (RigTransform){rv_cross(rolled_down,forward),rolled_down,forward,rv(0,0,0)};
}

static RigTransform r_weapon_aim(RigVector wrist,RigVector direction,RigVector muzzle_offset,
                                 float pitch,float roll) {
    if (g_vsync_count>2 && g_vsync_count-shoulder_target_frame<=1) {
        RigVector target=rv_sub(shoulder_target,wrist);
        // When the wall is already next to the weapon, keep its pose pointed forward.
        const float depth=rv_dot(target,direction);
        const float min_depth=fmaxf(8.0f,muzzle_offset.z+0.5f);
        const int passes=muzzle_offset.z>0 ? 4 : 2;
        if (depth<min_depth) target=rv_add(target,rv_scale(direction,min_depth-depth));
        // Only the transverse offset changes the bore's line of sight.
        muzzle_offset.z=0;
        for (int i=0;i<passes;++i)
            direction=rv_unit(rv_sub(target,r_transform(r_grip_frame(direction,0),muzzle_offset)));
    }
    const RigVector down=r_across(rv(0,1,0),direction);
    return r_grip_frame(rv_unit(rv_add(direction,rv_scale(down,pitch))),roll);
}

static void r_hand_basis(PlayerRig *rig,int joint,RigVector rest_forward,RigVector rest_down,
                         RigVector forward,RigVector down,float blend)
{
    RigTransform *m=&rig->world[joint];
    r_turn_branch(rig,joint,r_transform(*m,rest_forward),forward,blend);
    const RigVector axis=rv_unit(r_transform(*m,rest_forward));
    const RigVector from=r_across(r_transform(*m,rest_down),axis);
    const RigVector to=r_across(down,axis);
    const float roll=atan2f(rv_dot(axis,rv_cross(from,to)),rv_dot(from,to));
    r_rotate_branch(rig,joint,axis,roll*blend);
}
static float r_arm_reach(const PlayerRig *rig,int shoulder,int elbow,int wrist) {
    const RigVector middle=r_joint(rig,elbow);
    return rv_length(rv_sub(middle,r_joint(rig,shoulder)))+rv_length(rv_sub(r_joint(rig,wrist),middle));
}

// Maximum wrist travel along the aim axis while staying inside the arm's reach.
static float r_wrist_travel(RigVector base,RigVector shoulder,RigVector axis,float reach) {
    const RigVector offset=rv_sub(base,shoulder);
    const float along=rv_dot(offset,axis);
    return sqrtf(fmaxf(0,reach*reach-rv_dot(offset,offset)+along*along))-along;
}

static void r_aim_branch(PlayerRig *rig,int shoulder,int shoulder_skin,int elbow,int wrist,
                         RigVector goal,RigVector pole,float amount) {
    const RigVector base=r_joint(rig,shoulder);
    const RigVector upper=rv_sub(r_joint(rig,elbow),base);
    const RigVector wrist_position=r_joint(rig,wrist);
    RigVector fore=rv_sub(wrist_position,r_joint(rig,elbow));
    const float u=rv_length(upper),f=rv_length(fore);
    const RigVector reach=rv_sub(r_mix(wrist_position,goal,amount),base);
    float dist=rv_length(reach);
    if (u<0.01f || f<0.01f || dist<0.01f) return;
    const RigVector forward=rv_scale(reach,1/dist);
    const RigVector native_bend=r_across(upper,rv_unit(rv_sub(wrist_position,base)));
    RigVector bend=r_across(r_mix(native_bend,r_across(pole,forward),amount),forward);
    if (rv_dot(bend,bend)<0.5f) bend=r_across(pole,forward);
    dist=fmaxf(fabsf(u-f)+0.01f,fminf(dist,u+f-0.01f));
    const float along=(u*u-f*f+dist*dist)/(2*dist);
    const RigVector bend_at=rv_add(rv_scale(forward,along),rv_scale(bend,sqrtf(fmaxf(0,u*u-along*along))));
    const RigVector target_wrist=rv_add(base,rv_scale(forward,dist));
    const RigVector target_elbow=rv_add(base,bend_at);
    r_turn_branch(rig,shoulder_skin,upper,bend_at,0.75f);
    r_turn_branch(rig,shoulder,upper,bend_at,1);
    fore=rv_sub(r_joint(rig,wrist),r_joint(rig,elbow));
    r_turn_branch(rig,elbow,fore,rv_sub(target_wrist,target_elbow),1);
}

static void write_rig_bone(const PlayerRig* rig, int i)
{
    const uint32_t m=PLAYER_SKIN_MATRICES+64*i;
    rig_write(m,rig->world[i].x);
    rig_write(m+16,rig->world[i].y);
    rig_write(m+32,rig->world[i].z);
    rig_write(m+48,rig->world[i].t);
}
static uint32_t shoulder_pose_header;
// ---- clip playback rate ----
// The player's motion mixes up to six channels (player + 3128 + 76 * n; + 20 = 1 while in use, + 24 clip index,
// + 28 frame count, + 32 time in frames, + 36 previous time, + 64 blend rate: the clips fading in and out).
// The game advances every time by one frame per game frame and loops at count - 1. Movement in the world
// comes from a speed, not from the clip, so when Bruce moves at another speed than a clip was made for, his
// feet slide. The port keeps its own fractional time for the locomotion clips and writes it just before the
// pose is built (the game samples between keyframes): each advances at Bruce's real speed / the natural
// speed of that clip (clip_natural), so even during a blend from one clip to another both keep their feet.
// The clip index is a small number; the id the rest of the port knows (player + 5012) is learned when a
// clip comes in (blend rate > 0, time near 0). Measured with the handgun: 0x26 walk (44 frames), 0x25
// backpedal (39), 0x2B side-step right (63), 0x28 side-step left (57).
enum { CLIP_CHANNELS = 6 };
static struct { uint32_t player, header, joints; unsigned long frame; float time[CLIP_CHANNELS]; uint32_t clip[CLIP_CHANNELS]; int own[CLIP_CHANNELS];
                uint32_t idx[24], id[24]; int n; float rate[CLIP_CHANNELS]; } clip_clock;
static uint32_t clip_id_of(uint32_t p, uint32_t base, uint32_t index)
{
    const unsigned length=rd32(base+28);
    if (clip_clock.joints==FONGLING_JOINTS) {
        // A shared index is not a shared animation. 0x28/121 is an idle channel.
        if (index==0x5e && length==77) return 2804512;
        if (index==0x63 && length==59) return 2804576;
        if (index==0x60 && length==59) return 2804584;
        if (index==0x5d && length==37) return 2804520;
        if (length==121) return 0;
    }
    for (int i = 0; i < clip_clock.n; ++i) if (clip_clock.idx[i] == index) return clip_clock.id[i];
    if (guest_float(base + 64) > 0 && guest_float(base + 32) < 3) {   // just came in: the clip in player + 5012
        const uint32_t id = rd32(p + 5012);
        if (clip_clock.n < 24) { clip_clock.idx[clip_clock.n] = index; clip_clock.id[clip_clock.n] = id; clip_clock.n++; }
        return id;
    }
    if (clip_clock.joints!=BRUCE_JOINTS) return 0;
    switch (index) {   // (before one was seen coming in)
    case 0x26: return 2803072;
    case 0x25: return 2803080;
    case 0x2B: return 2803136;
    case 0x28: return 2803144;
    }
    return 0;
}
static float clip_rate_for(uint32_t p, uint32_t base, uint32_t index)
{
    const uint32_t id = clip_id_of(p, base, index);
    const unsigned mode = rd32(p + 5208);
    if (mode > 1 || g_vsync_count - g_pc_em_jogo_vs > 3 || locomotion.player != p || g_vsync_count - locomotion.last_frame > 2) return 1;
    const float natural = clip_natural(id);
    if (natural <= 0) return 1;
    // While sliding along a wall the character may advance at a fraction of
    // a normal stride. Do not force a third of a full walk in that case.
    return fmaxf(mode==0 && natural>0.5f ? 0.14f : 0.35f, fminf(2.2f, locomotion.speed / natural));
}
static void clip_clock_apply(uint32_t p)
{
    const uint32_t joints=rd32(shoulder_pose_header+36);
    if (clip_clock.player != p || clip_clock.header!=shoulder_pose_header || clip_clock.joints!=joints ||
        g_vsync_count-clip_clock.frame>3) {
        memset(&clip_clock, 0, sizeof clip_clock);
        clip_clock.player = p; clip_clock.header=shoulder_pose_header; clip_clock.joints=joints;
    }
    if (clip_clock.frame == g_vsync_count) return;   // once per game frame
    const unsigned long passed = clip_clock.frame ? g_vsync_count - clip_clock.frame : 1;
    clip_clock.frame = g_vsync_count;
    static float test = -1; if (test < 0) { const char* e = getenv("RDA_CLIPVEL"); test = e ? (float)atof(e) : 0; }
    static int off = -1; if (off < 0) off = getenv("RDA_SEM_SINCRONIA") != NULL;   // test: the game's own clip speed
    if (off) return;
    for (int ch = 0; ch < CLIP_CHANNELS; ++ch) {
        const uint32_t base = p + 3128 + 76 * ch;
        const uint32_t count = rd32(base + 28), clip = rd32(base + 24);
        const float now = guest_float(base + 32);
        if (rd32(base + 20) != 1 || count < 3 || count > 4000 || !(now >= 0) || now > count) { clip_clock.own[ch] = 0; continue; }
        float rate = test > 0 ? test : clip_rate_for(p, base, clip);
        const float loop = (float)(count - 1);
        // still the clip the port is timing, and the game only moved it on by its own frames?
        float expect = clip_clock.time[ch] + (float)passed; if (expect >= loop) expect -= loop;
        const int same = clip_clock.own[ch] && clip_clock.clip[ch] == clip && fabsf(now - expect) < 1.5f;
        if (same && test<=0 && rate!=1 && passed<=3) {
            const float k=passed==1 ? 0.55f : passed==2 ? 0.80f : 0.91f;
            rate=clip_clock.rate[ch]+k*(rate-clip_clock.rate[ch]);
        }
        clip_clock.rate[ch] = rate;
        if (!same && fabsf(rate - 1.0f) < 0.001f) { clip_clock.own[ch] = 0; continue; }   // nothing to change
        float t = same ? clip_clock.time[ch] + rate * (float)passed : now;
        while (t >= loop) t -= loop;
        clip_clock.time[ch] = t; clip_clock.clip[ch] = clip; clip_clock.own[ch] = 1;
        guest_write_float(base + 32, t);
    }
}
static void pose_begin(Ctx *c)
{
    if (g_shoulder_aim && c->r[31].uw==0x17678C && c->r[19].uw==g_jogador+512 && c->r[5].uw==PLAYER_SKIN_MATRICES) {
        shoulder_pose_header=rd32(c->r[4].uw);
        if (shoulder_pose_header && ok_end(shoulder_pose_header+36)) clip_clock_apply(g_jogador);
    }
}

static float shoulder_reload(void)
{
    if (rd32(SHOULDER_SHOT_STATE+792)!=2) return 0;
    const float length=fmaxf(1,rd32(SHOULDER_SHOT_STATE+800));
    return fminf(1,fmaxf(0,1-(float)rd32(SHOULDER_SHOT_STATE+796)/length));
}

// Upper-body layering while aiming. The game's walk, backpedal and combat side-step
// clips bend the spine for their own (first-person) presentation, which looks hunched
// and twisted behind the shoulder camera. While Bruce stands still with the weapon up,
// keep the native aiming pose of the spine and everything above it, relative to a
// yaw-only frame at the hips. While he moves, rebuild that branch from the stored pose
// on top of the moving hips, so the legs keep the native step and the torso keeps the
// native aim. The arm IK below then runs on the stable torso.
// The stored poses (one per weapon and skeleton) are kept in config\aim_pose.bin, so they
// apply from the first step of the next session. Before a weapon has one, a procedural
// stance (spine upright, shoulders bladed like the native aim) stands in. The layer eases
// in and out, so starting, stopping and switching poses do not pop.
typedef struct { uint32_t skeleton, weapon; RigTransform rel[FONGLING_JOINTS]; } AimPose;
enum { AIM_POSES = 24 };
char g_aim_pose_path[512];   // win_main.c: <game>\config\aim_pose.bin
static struct {
    uint32_t skeleton, weapon;
    int still, loaded, idx, saved;   // idx: pose for the current weapon (-1: none yet)
    float weight;                    // how much of the layer is applied now (eased)
    int n;
    AimPose poses[AIM_POSES];
} aim_rest = { 0, 0xFFFFFFFFu, 0, 0, -1, 0, 0, 0 };
// Native standing aim, measured from the stored handgun pose in the hip frame: shoulder line
// yaw, and the spine's forward and sideways lean (radians).
// The game's Y axis points down, so "up" is -Y.
static const float AIM_STANCE_YAW = -0.606f, AIM_STANCE_PITCH = 0.130f, AIM_STANCE_ROLL = 0.109f;

static void aim_pose_load(void)
{
    aim_rest.loaded = 1;
    if (!g_aim_pose_path[0]) return;
    FILE* f = fopen(g_aim_pose_path, "rb");
    if (!f) return;
    uint32_t magic = 0, n = 0, size = 0;
    const size_t legacy_size=sizeof(AimPose)-(FONGLING_JOINTS-BRUCE_JOINTS)*sizeof(RigTransform);
    if (fread(&magic, 4, 1, f) == 1 && magic == 0x31504152u && fread(&size, 4, 1, f) == 1 &&
        (size == sizeof(AimPose) || size == legacy_size) && fread(&n, 4, 1, f) == 1 && n <= AIM_POSES) {
        for (uint32_t i=0; i<n; ++i) {
            AimPose pose={0};
            if (fread(&pose,size,1,f)!=1) break;
            aim_rest.poses[aim_rest.n++]=pose;
        }
    }
    fclose(f);
}
// Saving: writing the file took up to 6 ms (create, write, close, replace), a visible hitch the first time Bruce
// stood still aiming with each weapon. A copy of the poses is written by a short-lived thread instead; the
// .tmp + rename keeps the file whole even if the game closes mid-write.
typedef struct { char path[520]; uint32_t n; AimPose poses[AIM_POSES]; } AimPoseFile;
static volatile int aim_save_busy;
static void aim_pose_write(AimPoseFile* d)
{
    char tmp[540];
    snprintf(tmp, sizeof tmp, "%s.tmp", d->path);
    FILE* f = fopen(tmp, "wb");
    if (f) {
        const uint32_t magic = 0x31504152u, size = sizeof(AimPose), n = d->n;
        int ok = fwrite(&magic, 4, 1, f) == 1 && fwrite(&size, 4, 1, f) == 1 && fwrite(&n, 4, 1, f) == 1 &&
                 fwrite(d->poses, sizeof(AimPose), n, f) == n;
        if (fclose(f) != 0) ok = 0;
        if (ok) { remove(d->path); ok = rename(tmp, d->path) == 0; }
        if (!ok) remove(tmp);
    }
    free(d);
    __atomic_store_n(&aim_save_busy, 0, __ATOMIC_RELEASE);
}
static void __cdecl aim_pose_write_thread(void* d) { aim_pose_write((AimPoseFile*)d); }
static int aim_pose_save(void)   // 0: a save is still being written, try again later
{
    if (!g_aim_pose_path[0]) return 1;
    if (__atomic_exchange_n(&aim_save_busy, 1, __ATOMIC_ACQ_REL)) return 0;
    AimPoseFile* d = (AimPoseFile*)malloc(sizeof *d);
    if (!d) { __atomic_store_n(&aim_save_busy, 0, __ATOMIC_RELEASE); return 1; }
    snprintf(d->path, sizeof d->path, "%s", g_aim_pose_path);
    d->n = (uint32_t)aim_rest.n;
    memcpy(d->poses, aim_rest.poses, sizeof(AimPose) * d->n);
    extern uintptr_t __cdecl _beginthread(void (__cdecl *)(void*), unsigned, void*);
    if (_beginthread(aim_pose_write_thread, 0, d) == (uintptr_t)-1) aim_pose_write(d);   // no thread: write here
    return 1;
}
static RigTransform aim_hip_frame(const PlayerRig *rig)
{
    const RigLayout *j=rig->layout;
    const float yaw=guest_float(g_jogador+100), s=sinf(yaw), c=cosf(yaw);
    const int hip=j->hips;
    return (RigTransform){rv(c,0,-s),rv(0,1,0),rv(s,0,c),r_joint(rig,hip)};
}
static RigVector aim_to_local(RigTransform f,RigVector v) { return rv(rv_dot(f.x,v),rv_dot(f.y,v),rv_dot(f.z,v)); }
static RigVector aim_to_world(RigTransform f,RigVector v) { return rv_add(rv_add(rv_scale(f.x,v.x),rv_scale(f.y,v.y)),rv_scale(f.z,v.z)); }
static RigVector aim_chest(const PlayerRig *rig) {
    const RigLayout *j=rig->layout;
    return rv_scale(rv_add(r_joint(rig,j->r_shoulder),r_joint(rig,j->l_shoulder)),0.5f);
}
// keeps the axis lengths of `base` and makes the blended basis orthogonal again
static RigTransform aim_blend(RigTransform base,RigTransform goal,float t)
{
    RigTransform m={r_mix(base.x,goal.x,t),r_mix(base.y,goal.y,t),r_mix(base.z,goal.z,t),r_mix(base.t,goal.t,t)};
    const float lx=rv_length(base.x), ly=rv_length(base.y), lz=rv_length(base.z);
    const RigVector x=rv_unit(m.x);
    const RigVector y=rv_unit(rv_sub(m.y,rv_scale(x,rv_dot(m.y,x))));
    RigVector z=rv_cross(x,y);
    if (rv_dot(z,m.z)<0) z=rv_scale(z,-1);
    m.x=rv_scale(x,lx); m.y=rv_scale(y,ly); m.z=rv_scale(z,lz);
    return m;
}
static void aim_upper_body(PlayerRig *rig,int busy)
{
    const RigLayout *j=rig->layout;
    const uint32_t p=g_jogador;
    if (!aim_rest.loaded) aim_pose_load();
    const uint32_t inventory=rd32(0x002DE16C);
    const uint32_t weapon=ok_end(inventory+20) ? rd32(inventory+20) : 0xFFFFFFFFu;
    // The stored pose is relative to the hips, so it survives room changes (new player
    // object). A different weapon or a different character skeleton needs a new one.
    const uint32_t skeleton=(uint32_t)(int)rig->bind[j->r_wrist].x*31u+(uint32_t)(int)rig->bind[j->r_wrist].y*7u+(uint32_t)(int)rig->bind[j->torso].z;
    if (aim_rest.skeleton!=skeleton || aim_rest.weapon!=weapon) {
        aim_rest.skeleton=skeleton; aim_rest.weapon=weapon; aim_rest.still=0; aim_rest.idx=-1; aim_rest.saved=0; aim_rest.weight=0;
        for (int i=0;i<aim_rest.n;++i) if (aim_rest.poses[i].skeleton==skeleton && aim_rest.poses[i].weapon==weapon) { aim_rest.idx=i; break; }
    }
    const int input=shoulder_strafe_dir || shoulder_walk_dir;
    const int drifting=fabsf(guest_float(p+PLAYER_LATERAL_SPEED))>0.01f || fabsf(guest_float(p+PLAYER_FORWARD_SPEED))>0.01f;
    const int settled=rd32(p+5212)==8;
    aim_rest.still=(!input && !drifting && settled) ? aim_rest.still+1 : 0;
    const RigTransform f=aim_hip_frame(rig);
    if (aim_rest.still>=10 && !busy && (aim_rest.idx<0 || aim_rest.weight<0.04f)) {
        // standing still with the weapon up: this is the native aim; store it
        int k=aim_rest.idx;
        if (k<0) { k=aim_rest.n<AIM_POSES ? aim_rest.n++ : AIM_POSES-1; aim_rest.idx=k; aim_rest.saved=0; }
        AimPose *a=&aim_rest.poses[k];
        a->skeleton=skeleton; a->weapon=weapon;
        for (int i=0;i<rig->count;++i) {
            if (!r_inherits(rig,i,j->torso)) continue;
            const RigTransform w=rig->world[i];
            a->rel[i]=(RigTransform){aim_to_local(f,w.x),aim_to_local(f,w.y),aim_to_local(f,w.z),aim_to_local(f,rv_sub(w.t,f.t))};
        }
        if (!aim_rest.saved && aim_rest.still>=30) {   // settled for half a second: keep it for the next session
            aim_rest.saved=aim_pose_save();
            static int lg=-1; if (lg<0) lg=getenv("RDA_AIM_LOG")!=NULL;
            if (lg) {
                const RigVector sh=aim_to_local(f,rv_sub(r_joint(rig,j->r_shoulder),r_joint(rig,j->l_shoulder))), up=aim_to_local(f,rv_sub(aim_chest(rig),r_joint(rig,j->torso)));
                fprintf(stderr,"[aim] weapon %u: stance yaw %.3f pitch %.3f roll %.3f (saved %s)\n",weapon,atan2f(sh.z,sh.x),atan2f(up.z,-up.y),atan2f(up.x,-up.y),g_aim_pose_path);
            }
        }
    }
    // the layer: on while aiming and not standing still (the native standing aim needs no help)
    const float target=(settled && aim_rest.still<5) ? 1.0f : 0.0f;
    aim_rest.weight+=(target-aim_rest.weight)*0.22f;
    if (fabsf(aim_rest.weight-target)<0.01f) aim_rest.weight=target;
    const float w=aim_rest.weight;
    if (w<=0 || !settled) { if (!settled) aim_rest.weight=0; return; }
    if (aim_rest.idx>=0) {
        const AimPose *a=&aim_rest.poses[aim_rest.idx];
        for (int i=2;i<rig->count;++i) {
            if (!r_inherits(rig,i,j->torso)) continue;
            const RigTransform r=a->rel[i];
            const RigTransform goal={aim_to_world(f,r.x),aim_to_world(f,r.y),aim_to_world(f,r.z),rv_add(f.t,aim_to_world(f,r.t))};
            RigTransform m=w>=1 ? goal : aim_blend(rig->world[i],goal,w);
            if (i!=j->torso && w<1) {
                // Blend rotations only and place each joint from its (already blended) parent, so the
                // bones keep their length. Blending positions bone by bone stretched the arms by up to
                // a fifth in the step between standing and side-stepping (the "breaking" arm).
                const RigVector joint=r_point(rig->world[rig->parent[i]],rig->bind[i]);
                m.t=rv_sub(joint,r_transform(m,rig->bind[i]));
            }
            rig->world[i]=m;
        }
        return;
    }
    // no stored pose yet: stand the spine up and blade the shoulders like the native aim
    {
        const RigVector up_now=rv_sub(aim_chest(rig),r_joint(rig,j->torso));
        const RigVector up_goal=aim_to_world(f,rv_unit(rv(tanf(AIM_STANCE_ROLL),-1,tanf(AIM_STANCE_PITCH))));
        r_turn_branch(rig,j->torso,up_now,up_goal,w);
        const RigVector sh=rv_sub(r_joint(rig,j->r_shoulder),r_joint(rig,j->l_shoulder));
        const RigVector sh_flat=rv(sh.x,0,sh.z);
        const RigVector sh_goal=aim_to_world(f,rv(cosf(AIM_STANCE_YAW),0,sinf(AIM_STANCE_YAW)));
        if (rv_dot(sh_flat,sh_flat)>1e-6f) {
            const RigVector a=rv_unit(sh_flat), b=sh_goal;
            const float ang=atan2f(rv_dot(rv(0,1,0),rv_cross(a,b)),rv_dot(a,b));
            r_rotate_branch(rig,j->torso,rv(0,1,0),ang*w);
        }
    }
}

// Reload with the weapon down (mods.c recarga_quadro, R in shoulder mode; t = 0..1 of the reload). Drawn over
// whatever the legs do (standing, walking, running), on the arms only:
// The moves sit on the clicks of the game's reload sound (mods.c: 104 frames, the sound from frame 12):
//   0.00-0.13  the weapon comes up in front of the chest, canted so the grip faces the left hand
//   0.12-0.23  a flick of the wrist: the empty magazine drops out (sound: magazine out, 0.17)
//   0.09-0.27  the left hand goes down to the magazine pouch on the left of the belt
//   0.27-0.35  takes a new magazine
//   0.35-0.52  brings it up under the grip and pushes it in (0.52: the click, when mods.c moves the rounds)
//   0.56-0.74  over the top of the slide (or the charging handle) and pulls it back (sound: 0.72-0.74)
//   0.79-0.81  follows the slide forward (sound: 0.80)
//   0.81-1.00  the hand returns to the support grip and both arms ease back into the underlying pose
// Positions are in shoulder widths from the chest, so they fit any skeleton; the game's Y axis points down.
// Weapon slots (inventory + 20) and their ammunition (the game's table at 0x2DDFC0): 0, 2, 3 handgun rounds
// (0xA0: Handgun, Semi-automatic Handgun, Silencer Handgun), 1 shotgun shells (0xA1), 4 MAGNUM rounds (0xA3, the
// silver pistol: checked in captures with the dev mode, 2026-12-06), 5 grenades (0xA2), 6 and 7 the rifles.
// Before 2026-12-06 the port took 0xA2 for the Magnum: the Magnum was held and reloaded like a long gun and the
// grenade launcher like a pistol. Held in one hand with a pistol grip: the handguns, the Magnum, and (as it
// always was here) the grenade launcher.
static int weapon_pistol_grip(unsigned weapon_id)
{
    const uint32_t ammo_id=weapon_id<8 ? rd32(0x2DDFC0+4*weapon_id) : 0;
    return ammo_id==0xA0 || ammo_id==0xA2 || ammo_id==0xA3;
}
// The aim layer passes the weapon's axes in the wrist frame and the fore-end distance to the reload.
static struct { RigVector bore, down; float grip; unsigned weapon; const RigLayout *layout; } long_gun;
static float r_bump(float t,float a,float b) { t=(t-a)/(b-a); return t<=0||t>=1 ? 0 : sinf(t*3.14159265f); }
static float r_seg(float t,float a,float b) { return r_ease((t-a)/(b-a)); }
typedef struct { RigVector bore, down, muzzle, foregrip; } AimWeaponMesh;
// Barrel rings, vertical axes and fallback foregrips in Bruce's joint-13 bind space.
static const AimWeaponMesh aim_weapon_meshes[] = {
    [WEAPON_SHOTGUN] = {{-100.2f,17.3f,-46.5f},{-26,-1.7f,91.5f},{-3543.5f,-3322.7f,-1283.5f},{-953,474,-549}},
    [WEAPON_GRENADE] = {{-507.2f,91,-219.2f},{-144,30,323},{-3019.7f,-3417.5f,-989.5f},{-825,230,-405}},
    [WEAPON_ASSAULT] = {{-261.5f,45,-114},{-39,4.8f,92},{-3171,-3396,-1034.7f},{-1030,340,-530}},
};
// Fongling's meshes use joint 34 and a different bind orientation, including the four handgun variants.
static const AimWeaponMesh fongling_weapon_meshes[] = {
    [0]              = {{-79,0,-23},{-.27f,0,1},{-2461,-3654.5f,-583},{0,0,0}},
    [WEAPON_SHOTGUN] = {{-114,0,-33},{-12,0,100},{-3891,-3658,-1040},{-1000,0,-590}},
    [2]              = {{-100,0,-27},{-.27f,0,1},{-2487,-3653.2f,-560},{0,0,0}},
    [3]              = {{-316,0,-91},{-.27f,0,1},{-2700.3f,-3647.5f,-656},{0,0,0}},
    [WEAPON_MAGNUM]  = {{-100,0,-27},{-.27f,0,1},{-2480,-3647,-609},{0,0,0}},
    [WEAPON_GRENADE] = {{-347,0,-93},{-.27f,0,1},{-3269.7f,-3660,-806},{-840,65,-285}},
    [WEAPON_ASSAULT] = {{-166,0,-42},{-.27f,0,1},{-3429.3f,-3653.5f,-824},{-1020,150,-414}},
    [WEAPON_PARTICLE]= {{-146,0,-36},{-.27f,0,1},{-3919,-3639,-1053},{-1110,165,-441}},
};

static const AimWeaponMesh *r_weapon_mesh(const PlayerRig *rig,unsigned weapon) {
    const RigLayout *j=rig->layout;
    if (rig->parent[j->weapon]!=j->r_wrist) return NULL;
    if (j==&fongling_rig && weapon<sizeof fongling_weapon_meshes/sizeof *fongling_weapon_meshes)
        return &fongling_weapon_meshes[weapon];
    if (j==&bruce_rig && (weapon==WEAPON_SHOTGUN || weapon==WEAPON_GRENADE || weapon==WEAPON_ASSAULT))
        return &aim_weapon_meshes[weapon];
    return NULL;
}

typedef struct { float retract, tuck, pitch, roll, torso, pump; } AimWeaponRecoil;

static AimWeaponRecoil aim_weapon_recoil(unsigned weapon,float frame,float burst) {
    if (weapon==WEAPON_ASSAULT) {
        const float pulse=(0.76f+0.24f*r_seg(frame,0,1))*(1-r_seg(frame,1,6));
        const float pressure=burst*(1-r_seg(frame,3,19));
        return (AimWeaponRecoil){0.28f*pulse,0.080f*pulse+0.045f*pressure,
            -0.071f*pulse-0.051f*pressure,0.014f*pulse,0.016f*pulse+0.023f*pressure,0};
    }
    if (weapon==WEAPON_PARTICLE) {
        const float pulse=(0.65f+0.35f*r_seg(frame,0,4))*(1-r_seg(frame,4,22));
        return (AimWeaponRecoil){0.62f*pulse,0.14f*pulse,-0.17f*pulse,0.025f*pulse,0.045f*pulse,0};
    }
    const int grenade=weapon==WEAPON_GRENADE;
    // The shoulder absorbs the impact first. The heavier launcher takes longer to settle.
    const float kick=(0.8f+0.2f*r_seg(frame,0,2))*(1-r_seg(frame,2,grenade ? 13 : 10));
    const float lift=(0.62f+0.38f*r_seg(frame,0,3))*(1-r_seg(frame,3,grenade ? 17 : 14));
    const float settle=r_seg(frame,grenade ? 12 : 9,grenade ? 18 : 15)*(1-r_seg(frame,grenade ? 18 : 15,grenade ? 27 : 23));
    if (grenade) return (AimWeaponRecoil){0.88f*kick,0.28f*kick-0.038f*settle,
        -0.30f*lift+0.030f*settle,0.036f*kick-0.012f*settle,0.083f*kick-0.018f*settle,0};
    const float pump=r_seg(frame,8,14)*(1-r_seg(frame,16,23));
    return (AimWeaponRecoil){0.70f*kick,0.22f*kick-0.035f*settle,-0.26f*lift+0.035f*settle,
        0.044f*kick-0.013f*settle,0.060f*kick-0.018f*settle,0.20f*pump};
}
static float reload_aim_weight(float t) { return r_seg(t,0,0.13f)*(1-r_seg(t,0.86f,1)); }
// Where the support hand holds the weapon in the aim (set by pose_finish while the aim layer is fully on), so
// an aimed reload starts and ends exactly there.
static struct { RigVector world, local, fingers, palm; unsigned long frame; int have;
                RigVector gun_at, gun_fingers, gun_palm; uint32_t gun_weapon; const RigLayout *layout; } aim_grip;
// a direction into / out of a joint's own frame (unit axes: the skin matrices may carry a scale)
static RigVector r_to_frame(RigTransform m,RigVector v) { return rv(rv_dot(rv_unit(m.x),v),rv_dot(rv_unit(m.y),v),rv_dot(rv_unit(m.z),v)); }
static RigVector r_from_frame(RigTransform m,RigVector v) { return rv_add(rv_scale(rv_unit(m.x),v.x),rv_add(rv_scale(rv_unit(m.y),v.y),rv_scale(rv_unit(m.z),v.z))); }
static RigVector r_mesh_axis(const PlayerRig *rig,RigVector axis) {
    const RigLayout *j=rig->layout;
    return r_to_frame(rig->world[j->r_wrist],r_transform(rig->world[j->weapon],rv_unit(axis)));
}
// The support hand in the aim, in the weapon hand's own frame (set by pose_finish while the aim is fully on).
// An aimed reload starts and ends with the left hand there, so it rides on the weapon as it comes down to the
// chest and goes back up. (It was a point fixed in front of the chest where the aimed weapon had been: for the
// first and last tenth of the reload the left arm reached straight out into the air, the "stretched" arm.)
static void aim_grip_store(const PlayerRig *rig,uint32_t weapon)
{
    const RigLayout *j=rig->layout;
    const RigTransform h=rig->world[j->r_wrist];
    aim_grip.gun_at=r_to_frame(h,rv_sub(r_joint(rig,j->l_wrist),r_joint(rig,j->r_wrist)));
    aim_grip.gun_fingers=r_to_frame(h,rv_unit(r_transform(rig->world[j->l_wrist],rv(0.89f,0,-0.45f))));
    aim_grip.gun_palm=r_to_frame(h,rv_unit(r_transform(rig->world[j->l_wrist],rv(0,1,0))));
    aim_grip.gun_weapon=weapon; aim_grip.layout=j;
}
// A reload target pulled softly inside the arm's reach: past 86 % of the reach the distance is eased so the
// arm never locks fully straight (a locked arm and the shoulder skin bone turned with it read as stretched).
static RigVector r_soft_reach(const PlayerRig *rig,int shoulder,int elbow,int wrist,RigVector goal)
{
    const float L=r_arm_reach(rig,shoulder,elbow,wrist);
    const RigVector base=r_joint(rig,shoulder), d=rv_sub(goal,base);
    const float n=rv_length(d), knee=0.86f*L, room=0.10f*L;
    if (!(L>1) || n<=knee) return goal;
    return rv_add(base,rv_scale(d,(knee+room*(1-expf(-(n-knee)/room)))/n));
}
static void reload_lowered(PlayerRig *rig,float t,float face,int aimed)
{
    const RigLayout *j=rig->layout;
    if (rig->parent[j->r_elbow]!=j->r_shoulder || rig->parent[j->l_elbow]!=j->l_shoulder) return;
    RigVector up=rv(0,-1,0), down=rv(0,1,0);
    const RigTransform hips=aim_hip_frame(rig);
    RigVector fwd=rv_unit(r_rotate(hips.z,rv(0,1,0),sinf(face),cosf(face)));
    const RigVector shoulders=rv_sub(r_joint(rig,j->r_shoulder),r_joint(rig,j->l_shoulder));
    const float w=rv_length(shoulders);
    if (!(w>1.0f)) return;
    // The frame follows the hips: the shoulder line of the game's pose with the weapon down is bladed by about
    // 57 degrees, so it only gives the sign of "right" (toward joint 9).
    RigVector side=rv_unit(rv_cross(up,fwd));
    if (rv_dot(side,shoulders)<0) side=rv_scale(side,-1);
    // lowered: up and back faster, so less of the game's own reload clip (gun dangling at the hip) shows through
    const float weight=aimed ? reload_aim_weight(t) : r_seg(t,0,0.065f)*(1-r_seg(t,0.91f,1));
    // Aimed, the aim layer is fading out at the start and back in at the end: the support hand must hand over
    // in step with it, or the game's raw arm pose shows in between (hand at the right hip, palm up).
    // Lowered, the game's pose holds the pistol low in both hands, the left one cupped under it: that hand
    // must leave with the weapon too (it used to start 0.08 later and stay behind at the right hip, empty and
    // palm up, and come back the same way at the end).
    const float weight_left=weight;
    if (weight<=0.001f) return;

    const unsigned weapon_id=shoulder_weapon();
    const AimWeaponMesh *mesh=r_weapon_mesh(rig,weapon_id);
    const int handgun=weapon_pistol_grip(weapon_id) && (j==&bruce_rig || weapon_id!=WEAPON_GRENADE);
    const int particle=j==&fongling_rig && weapon_id==WEAPON_PARTICLE;
    const int cylinder=j==&fongling_rig && weapon_id==WEAPON_GRENADE;
    const int long_known=long_gun.layout==j && long_gun.weapon==weapon_id;
    const int shotgun=weapon_id==WEAPON_SHOTGUN && (mesh || long_known);
    const RigVector bind_bore=rv_unit(mesh ? r_mesh_axis(rig,mesh->bore) : handgun ? rv(-314,62,-153) :
        long_known ? long_gun.bore : rv_sub(rig->bind[j->weapon],rig->bind[j->r_wrist]));
    const RigVector bind_down=r_across(mesh ? r_mesh_axis(rig,mesh->down) : handgun ? rv_cross(bind_bore,rv(-7,-36,-1)) :
        long_known ? long_gun.down : rv(0,1,0),bind_bore);

    // a gentle lean toward the weapon, more while reaching the pouch
    const RigVector left_rest=r_joint(rig,j->l_wrist);
    // Lowered: where the game's pose puts the left hand on the weapon, in the weapon's own frame (bore, grip
    // down, across), position and turn. The hand starts and ends there, carried along as the weapon rises.
    // Captured in the first frames of the reload and kept: later the game's own reload clip moves that hand.
    static struct { RigVector at, fingers, palm; int have; } cup_s;
    if (t<0.06f) cup_s.have=0;
    RigVector cup_at=cup_s.at, cup_fingers=cup_s.fingers, cup_palm=cup_s.palm; int cup=!aimed && cup_s.have;
    if (!aimed && t<0.06f) {
        const RigVector rw=r_joint(rig,j->r_wrist);
        const RigVector rB=rv_unit(r_transform(rig->world[j->r_wrist],bind_bore));
        const RigVector rD=r_across(r_transform(rig->world[j->r_wrist],bind_down),rB);
        const RigVector rX=rv_cross(rB,rD), d=rv_sub(left_rest,rw);
        if (rv_dot(d,d)<0.81f*w*w) {   // only when the hand is on the weapon (within 0.9 shoulder widths)
            cup_at=rv(rv_dot(d,rB),rv_dot(d,rD),rv_dot(d,rX));
            const RigVector f=rv_unit(r_transform(rig->world[j->l_wrist],rv(0.89f,0,-0.45f))), q=rv_unit(r_transform(rig->world[j->l_wrist],rv(0,1,0)));
            cup_fingers=rv(rv_dot(f,rB),rv_dot(f,rD),rv_dot(f,rX)); cup_palm=rv(rv_dot(q,rB),rv_dot(q,rD),rv_dot(q,rX));
            cup=1; cup_s.at=cup_at; cup_s.fingers=cup_fingers; cup_s.palm=cup_palm; cup_s.have=1;
        }
    }
    {
        const RigVector spine=rv_sub(aim_chest(rig),r_joint(rig,j->torso));
        // only as much as the pose underneath does not lean already (running, the clip bends him well forward)
        const float bent=rv_dot(rv_unit(spine),fwd);
        const float lean=(0.10f*weight+0.06f*r_bump(t,0.12f,0.50f))*fmaxf(0,1-bent/0.35f);
        if (lean>0) r_turn_branch(rig,j->torso,spine,rv_add(spine,rv_scale(fwd,rv_length(spine)*lean)),1);
    }
    if (!aimed) {
        // Lowered, the hands work in the torso's own frame (its up along the spine): with world up, a body bent
        // forward by the run clip left the weapon and the belt pouch out in the air in front of him, and both
        // arms reached out for them. (Aimed, the aim layer keeps the torso upright, so the frames agree.)
        const RigVector spine_up=rv_unit(rv_sub(aim_chest(rig),r_joint(rig,j->torso)));
        if (rv_dot(spine_up,up)>0.5f) {
            up=spine_up; down=rv_scale(up,-1);
            fwd=r_across(fwd,up);
            side=rv_unit(rv_cross(up,fwd));
            if (rv_dot(side,rv_sub(r_joint(rig,j->r_shoulder),r_joint(rig,j->l_shoulder)))<0) side=rv_scale(side,-1);
        }
    }
    const RigVector chest=aim_chest(rig);
    if (aimed && aim_grip.frame==g_vsync_count) {
        const RigVector d=rv_sub(aim_grip.world,chest);
        aim_grip.local=rv(rv_dot(d,side)/w,rv_dot(d,up)/w,rv_dot(d,fwd)/w); aim_grip.have=1;
        // and how the hand is turned there (fingers and palm axes of the bind pose), in the same frame
        const RigVector f=rv_unit(r_transform(rig->world[j->l_wrist],rv(0.89f,0,-0.45f))), q=rv_unit(r_transform(rig->world[j->l_wrist],rv(0,1,0)));
        aim_grip.fingers=rv(rv_dot(f,side),rv_dot(f,up),rv_dot(f,fwd)); aim_grip.palm=rv(rv_dot(q,side),rv_dot(q,up),rv_dot(q,fwd));
    }
    const int aim_known=aim_grip.layout==j && aim_grip.gun_weapon==weapon_id;
    const int gun_grip=aimed && aim_known;   // aimed: the grip rides on the weapon
    const int use_grip=cup || gun_grip;
    #define AT(s,u,f) rv_add(chest,rv_add(rv_scale(side,(s)*w),rv_add(rv_scale(up,(u)*w),rv_scale(fwd,(f)*w))))
    RigVector grip_start=gun_grip && aim_grip.have ? AT(aim_grip.local.x,aim_grip.local.y,aim_grip.local.z) : left_rest;

    // ---- right hand: the weapon in front of the chest ----
    // magazine: the flick that drops the old one, the push of the new one, the slide back and its slam home;
    // shotgun: the thumb pushing each shell in, the pump back and forward
    const float drop=(shotgun || particle) ? 0 : r_bump(t,0.12f,0.23f);
    const float insert=shotgun ? 0.6f*(r_bump(t,0.36f,0.42f)+r_bump(t,0.61f,0.67f)) : r_bump(t,0.49f,0.56f);
    const float rack=shotgun ? r_seg(t,0.735f,0.775f)*(1-r_seg(t,0.785f,0.825f)) : r_seg(t,0.695f,0.74f)*(1-r_seg(t,0.79f,0.81f));
    const float slam=shotgun ? r_seg(t,0.785f,0.81f)*(1-r_seg(t,0.81f,0.86f)) : r_seg(t,0.79f,0.81f)*(1-r_seg(t,0.81f,0.87f));
    const float level=shotgun ? r_seg(t,0.70f,0.80f) : r_seg(t,0.80f,0.90f);
    // In front of the lower chest, a little right of centre, the muzzle only slightly up: the hands work close
    // to the body, where a real reload happens. (2026-12-02: it was at face height with the muzzle well up, and
    // from behind the gun stood beside the head.)
    // Long guns (2026-12-06): held lower, further right and pointing more forward than the pistol, so from behind
    // the weapon shows beside the body during the reload. With the pistol's numbers (0.34, -0.82, 0.72, the bore
    // 0.42 rad across the chest) a shotgun or rifle lay across the chest, hidden by the back for the whole
    // reload. RDA_RELOAD_LONGA_ANTIGA=1: the old numbers; RDA_RELOAD_LONGA="side,up,fwd,yaw,pitch" (test).
    static float longa[5]={0.58f,-1.00f,0.56f,0.10f,0.04f};
    {   static int lido; if (!lido) { lido=1;
            if (getenv("RDA_RELOAD_LONGA_ANTIGA")) { longa[0]=0.34f; longa[1]=-0.82f; longa[2]=0.72f; longa[3]=0.42f; longa[4]=0.16f; }
            const char* e=getenv("RDA_RELOAD_LONGA"); if (e) sscanf(e,"%f,%f,%f,%f,%f",&longa[0],&longa[1],&longa[2],&longa[3],&longa[4]); } }
    // the shotgun: at the right of the belly, the muzzle a little up and across, rolled so the loading port
    // under the receiver faces the left hand
    // (RDA_RELOAD_SG="side,up,fwd,yaw,pitch,cant,port_b,port_d" tests)
    static float sg[8]={0.30f,-0.80f,0.70f,0.40f,0.22f,0.70f,0.34f,0.02f};
    {   static int lido; if (!lido) { lido=1; const char* e=getenv("RDA_RELOAD_SG");
            if (e) sscanf(e,"%f,%f,%f,%f,%f,%f,%f,%f",&sg[0],&sg[1],&sg[2],&sg[3],&sg[4],&sg[5],&sg[6],&sg[7]); } }
    RigVector hold=handgun ? AT(0.20f,-0.74f,0.84f) : shotgun ? AT(sg[0],sg[1],sg[2]) : AT(longa[0],longa[1],longa[2]);
    if (particle) hold=AT(0.57f,-0.87f,0.56f);
    // shotgun: for the pump the weapon comes in closer to the body (the fore-end is far out in front of the
    // grip: held out where the shells go in, the pump was beyond the left arm's reach)
    if (shotgun) hold=r_mix(hold,AT(0.22f,-0.80f,0.36f),r_seg(t,0.66f,0.73f)*(1-r_seg(t,0.86f,0.95f)));
    hold=rv_add(hold,rv_add(rv_scale(up,(0.05f*insert-0.03f*slam-0.05f*drop)*w),rv_scale(fwd,(0.06f*slam-0.04f*rack)*w)));
    const float pitch=(handgun ? 0.20f : shotgun ? sg[4] : longa[4])+0.20f*drop-0.10f*level;
    const float yaw_in=handgun ? 0.40f : shotgun ? sg[3] : longa[3];
    const RigVector bore=rv_unit(rv_add(fwd,rv_add(rv_scale(up,pitch),rv_scale(side,-yaw_in))));
    const float cant=shotgun ? sg[5]*(1-0.75f*level) : ((cylinder ? 0.82f : 0.55f)+0.35f*drop)*(1-0.7f*level);
    const RigVector plumb=r_across(down,bore), outward=rv_cross(bore,plumb);
    RigVector gun_down=rv_unit(rv_add(rv_scale(plumb,cosf(cant)),rv_scale(outward,sinf(cant))));
    if (rv_dot(gun_down,side)>0) gun_down=rv_unit(rv_add(rv_scale(plumb,cosf(cant)),rv_scale(outward,-sinf(cant))));   // grip toward the left hand
    hold=r_soft_reach(rig,j->r_shoulder,j->r_elbow,j->r_wrist,hold);
    r_aim_branch(rig,j->r_shoulder,j->r_skin,j->r_elbow,j->r_wrist,hold,rv_add(rv_scale(side,0.70f),down),weight);
    r_hand_basis(rig,j->r_wrist,bind_bore,bind_down,bore,gun_down,weight);

    // ---- the head follows the weapon (the clearest sign of a reload, seen from behind) ----
    if (rig->parent[j->neck]==j->torso && rig->parent[j->head]==j->neck) {
        const float look=0.50f*r_seg(t,0.03f,0.16f)*(1-r_seg(t,0.82f,0.97f));
        const RigVector gun=r_point(rig->world[j->weapon],rig->bind[j->weapon]);
        const RigVector to_gun=rv_sub(gun,r_joint(rig,j->head));
        if (look>0.001f && rv_dot(to_gun,to_gun)>1) r_turn_branch(rig,j->neck,fwd,to_gun,look);
    }
    // ---- left hand: pouch, magazine well, slide ----
    if (weight_left>0.001f) {
        const RigVector wrist=r_joint(rig,j->r_wrist);
        const RigVector B=rv_unit(r_transform(rig->world[j->r_wrist],bind_bore));
        const RigVector D=r_across(r_transform(rig->world[j->r_wrist],bind_down),B);
        const RigVector U=rv_scale(D,-1);
        #define GUN(b,d) rv_add(wrist,rv_add(rv_scale(B,(b)*w),rv_scale(D,(d)*w)))
        const RigVector X=rv_cross(B,D);
        #define GUNDIR(v) rv_add(rv_scale(B,(v).x),rv_add(rv_scale(D,(v).y),rv_scale(X,(v).z)))
        if (cup) grip_start=rv_add(wrist,GUNDIR(cup_at));   // lowered: on the weapon where it is now
        else if (gun_grip) grip_start=rv_add(wrist,r_from_frame(rig->world[j->r_wrist],aim_grip.gun_at));   // aimed: likewise
        RigVector p;
        if (particle) {
            // The energy weapon charges in place: brace the housing and press its control with the support hand.
            const RigVector panel=rv_sub(GUN(0.72f,0.04f),rv_scale(X,0.28f*w));
            const RigVector start=use_grip ? grip_start : GUN(0.92f,0.22f);
            const float brace=r_seg(t,0.12f,0.40f)*(1-r_seg(t,0.67f,0.90f));
            p=r_mix(start,rv_add(panel,rv_scale(X,0.06f*w*r_bump(t,0.45f,0.57f))),brace);
            p=r_soft_reach(rig,j->l_shoulder,j->l_elbow,j->l_wrist,p);
            r_aim_branch(rig,j->l_shoulder,j->l_skin,j->l_elbow,j->l_wrist,p,rv_add(rv_scale(side,-0.55f),down),weight_left);
            r_hand_basis(rig,j->l_wrist,rv(0.89f,0,-0.45f),rv(0,1,0),B,X,weight_left*brace);
        } else if (shotgun) {
            // Shell by shell (2026-12-06): two trips to the shells on the front of the belt, each shell carried up
            // under the receiver and pushed into the loading port with the thumb; then the hand takes the pump and
            // racks it (back, forward) and returns to the support grip.
            const float gl=(long_known ? long_gun.grip : rv_length(mesh->foregrip))/w;
            const RigVector gun_right=rv_unit(rv_cross(D,B));
            const RigVector port=GUN(sg[6],sg[7]), port_below=rv_add(GUN(sg[6]-0.08f,sg[7]+0.20f),rv_scale(gun_right,-0.06f*w));
            // the pump: where the aim holds it (aim_grip, kept in the weapon hand's frame), with the same turn of
            // the hand; before the weapon was ever aimed, the native fore-end point
            RigVector pump=aim_known ? rv_add(wrist,r_from_frame(rig->world[j->r_wrist],aim_grip.gun_at)) : GUN(gl,0.09f);
            {   // still out of reach: the hand takes the pump further back (up to a third of the way to the grip)
                const RigVector ls=r_joint(rig,j->l_shoulder); const float reach=r_arm_reach(rig,j->l_shoulder,j->l_elbow,j->l_wrist)*0.93f;
                float slid=0;
                for (int k=0;k<6;++k) {
                    const float n=rv_length(rv_sub(pump,ls));
                    if (n<=reach || slid>=0.34f*gl*w) break;
                    const float step=fminf(n-reach,0.34f*gl*w-slid);
                    pump=rv_sub(pump,rv_scale(B,step)); slid+=step;
                }
            }
            const RigVector pump_back=rv_add(pump,rv_scale(B,-0.24f*w));
            const RigVector pouch=AT(-0.24f,-1.10f,0.62f), belly=AT(-0.10f,-0.92f,0.80f);
            const RigVector start=use_grip ? grip_start : pump;
            #define BEZ(a,cp,b,s) rv_add(rv_add(rv_scale((a),(1-(s))*(1-(s))),rv_scale((cp),2*(1-(s))*(s))),rv_scale((b),(s)*(s)))
            // shell k: out to the belt [0,1], takes it [1,2], up under the port [2,3], pushes it in [3,4]
            static const float trip[2][5]={{0.08f,0.20f,0.25f,0.35f,0.41f},{0.42f,0.50f,0.54f,0.61f,0.67f}};
            p=start;
            for (int k=0;k<2;++k) {
                const float *q=trip[k];
                if (t<q[0]) break;
                const RigVector from=k==0 ? start : port;
                if (t<q[1]) p=BEZ(from,belly,pouch,r_seg(t,q[0],q[1]));
                else if (t<q[2]) p=rv_add(pouch,rv_scale(down,0.05f*w*r_bump(t,q[1],q[2])));
                else if (t<q[3]) p=BEZ(pouch,belly,port_below,r_seg(t,q[2],q[3]));
                else p=r_mix(port_below,port,r_seg(t,q[3],q[4]));
            }
            #undef BEZ
            if (t>=0.67f) p=r_mix(port,pump,r_seg(t,0.67f,0.735f));
            if (t>=0.735f) p=r_mix(pump,pump_back,rack);   // rack: back, then forward
            if (t>=0.86f) p=r_mix(pump,start,r_seg(t,0.86f,0.94f));
            p=r_soft_reach(rig,j->l_shoulder,j->l_elbow,j->l_wrist,p);
            r_aim_branch(rig,j->l_shoulder,j->l_skin,j->l_elbow,j->l_wrist,p,rv_add(rv_add(rv_scale(side,-0.55f),down),rv_scale(fwd,-0.45f)),weight_left);
            {   // the palm: to the body at the belt; up under the port with a shell (fingers along the bore, the
                // thumb pushes); up under the pump with the fingers round its right side; then the aim's grip
                const RigVector pump_f=aim_known ? rv_unit(r_from_frame(rig->world[j->r_wrist],aim_grip.gun_fingers)) : rv_unit(rv_add(rv_scale(gun_right,0.75f),rv_scale(B,0.55f)));
                const RigVector pump_p=aim_known ? rv_unit(r_from_frame(rig->world[j->r_wrist],aim_grip.gun_palm)) : U;
                const RigVector grip_f=gun_grip ? rv_unit(r_from_frame(rig->world[j->r_wrist],aim_grip.gun_fingers)) : cup ? rv_unit(GUNDIR(cup_fingers)) : pump_f;
                const RigVector grip_p=gun_grip ? rv_unit(r_from_frame(rig->world[j->r_wrist],aim_grip.gun_palm)) : cup ? rv_unit(GUNDIR(cup_palm)) : U;
                float carry=0;
                for (int k=0;k<2;++k) carry=fmaxf(carry,r_seg(t,trip[k][2]+0.02f,trip[k][3])*(1-r_seg(t,trip[k][4],trip[k][4]+0.04f)));
                const float leave=r_seg(t,0.06f,0.18f), on_pump=r_seg(t,0.67f,0.73f), back=r_seg(t,0.86f,0.94f);
                RigVector fingers=rv_unit(r_mix(grip_f,down,leave)), palm=rv_unit(r_mix(grip_p,rv_scale(fwd,-1),leave));
                fingers=rv_unit(r_mix(fingers,B,carry)); palm=rv_unit(r_mix(palm,U,carry));
                fingers=rv_unit(r_mix(fingers,pump_f,on_pump)); palm=rv_unit(r_mix(palm,pump_p,on_pump));
                fingers=rv_unit(r_mix(fingers,grip_f,back)); palm=rv_unit(r_mix(palm,grip_p,back));
                r_hand_basis(rig,j->l_wrist,rv(0.89f,0,-0.45f),rv(0,1,0),fingers,palm,weight_left);
            }
        } else {
            const RigVector magwell=handgun ? GUN(0.14f,0.30f) : cylinder ? GUN(0.72f,0.20f) : GUN(0.55f,0.30f);
            const RigVector below=rv_add(magwell,rv_add(rv_scale(D,0.30f*w),rv_scale(side,-0.10f*w)));
            const RigVector slide_front=handgun ? GUN(0.16f,-0.24f) : GUN(0.36f,-0.20f);
            const RigVector slide_back=rv_add(slide_front,rv_scale(B,-(handgun ? 0.26f : 0.22f)*w));
            // After the slide the hand goes back to where it supports the weapon (beside the grip, or under the
            // fore-end of a long gun), so the aim layer takes it over from there. It used to swing off to the
            // right of the slide with the palm turned out, which read as a broken wrist from behind.
            const RigVector let_go=use_grip ? grip_start : handgun ? rv_add(GUN(0.02f,0.22f),rv_scale(side,-0.14f*w)) : GUN(0.70f,0.18f);
            // the pouch on the front left of the belt: low on the side (down 1.32, out 0.52) the arm hung straight
            // and the hand reached behind the hip, which read as the arm being pulled
            const RigVector pouch=AT(-0.24f,-1.10f,0.62f);   // (in front of the belly: aiming, the hips turn ~35 degrees from the chest)
            // The trips to the pouch and back are curves in front of the belly (quadratic Bezier through a
            // point there). In a straight line from the grip, the hand went down the right side of the body
            // first, palm up, before crossing to the pouch on the left.
            #define BEZ(a,cp,b,s) rv_add(rv_add(rv_scale((a),(1-(s))*(1-(s))),rv_scale((cp),2*(1-(s))*(s))),rv_scale((b),(s)*(s)))
            const RigVector belly_out=AT(-0.08f,-0.92f,0.78f), belly_back=AT(-0.14f,-0.88f,0.86f);
            const float s_out=r_seg(t,0.09f,0.27f), s_back=r_seg(t,0.35f,0.46f);
            p=rv_add(BEZ(grip_start,belly_out,pouch,s_out),rv_scale(down,0.05f*w*r_bump(t,0.27f,0.35f)));
            if (t>=0.35f) p=BEZ(pouch,belly_back,below,s_back);
            #undef BEZ
            if (t>=0.46f) p=r_mix(below,magwell,r_seg(t,0.46f,0.52f));
            if (t>=0.56f) p=rv_add(r_mix(magwell,slide_front,r_seg(t,0.56f,0.67f)),rv_scale(side,-0.12f*w*r_bump(t,0.56f,0.67f)));
            if (t>=0.695f) p=r_mix(slide_front,slide_back,rack);
            if (t>=0.81f) p=r_mix(slide_front,let_go,r_seg(t,0.81f,0.88f));
            // elbow down and a little back, tucked in (out to the side it flared like a chicken wing)
            p=r_soft_reach(rig,j->l_shoulder,j->l_elbow,j->l_wrist,p);
            r_aim_branch(rig,j->l_shoulder,j->l_skin,j->l_elbow,j->l_wrist,p,rv_add(rv_add(rv_scale(side,-0.55f),down),rv_scale(fwd,-0.45f)),weight_left);
            {   // the left hand's palm (bind: fingers along (0.89, 0, -0.45), palm toward + y): toward the body at the
                // pouch, up under the grip with the magazine, down over the slide to rack it
                const RigVector across=rv_unit(rv_cross(U,B));
                RigVector fingers=down, palm=rv_scale(fwd,-1);
                #define DIR(v) rv_add(rv_scale(side,(v).x),rv_add(rv_scale(up,(v).y),rv_scale(fwd,(v).z)))
                const RigVector grip_fingers=cup ? rv_unit(GUNDIR(cup_fingers)) : gun_grip ? rv_unit(r_from_frame(rig->world[j->r_wrist],aim_grip.gun_fingers)) :
                                             use_grip ? rv_unit(DIR(aim_grip.fingers)) : down,
                                grip_palm=cup ? rv_unit(GUNDIR(cup_palm)) : gun_grip ? rv_unit(r_from_frame(rig->world[j->r_wrist],aim_grip.gun_palm)) :
                                          use_grip ? rv_unit(DIR(aim_grip.palm)) : rv_scale(fwd,-1);
                #undef DIR
                {   const float leave=use_grip ? r_seg(t,0.09f,0.24f) : 1;   // aimed: turn away from the grip on the way down
                    fingers=rv_unit(r_mix(grip_fingers,fingers,leave)); palm=rv_unit(r_mix(grip_palm,palm,leave)); }
                const float carry=r_seg(t,0.33f,0.42f), over=r_seg(t,0.57f,0.66f), away=r_seg(t,0.81f,0.88f);
                fingers=rv_unit(r_mix(r_mix(fingers,B,carry),across,over));
                palm=rv_unit(r_mix(r_mix(palm,U,carry),D,over));
                // letting go of the slide: the hand's own turn fades out, so it settles into the support grip of
                // the pose underneath (the aim, coming back) instead of being twisted palm-out
                if (use_grip) {   // aimed: back into the grip as it is in the aim
                    fingers=rv_unit(r_mix(fingers,grip_fingers,away)); palm=rv_unit(r_mix(palm,grip_palm,away));
                    r_hand_basis(rig,j->l_wrist,rv(0.89f,0,-0.45f),rv(0,1,0),fingers,palm,weight_left);
                } else r_hand_basis(rig,j->l_wrist,rv(0.89f,0,-0.45f),rv(0,1,0),fingers,palm,0.85f*weight_left*(1-away));
            }
        }
        #undef GUN
        #undef GUNDIR
        static int lg=-1; if (lg<0) lg=getenv("RDA_RELOAD_LOG")!=NULL;
        if (lg && (g_vsync_count%6)==0)
        {
            #define LOC(v) rv_dot(rv_sub(v,chest),side)/w,rv_dot(rv_sub(v,chest),up)/w,rv_dot(rv_sub(v,chest),fwd)/w
            const RigVector r12=r_joint(rig,j->r_wrist), l19=r_joint(rig,j->l_wrist), mz=r_point(rig->world[j->weapon],rig->bind[j->weapon]);
            fprintf(stderr,"[reload] t %.2f w %.0f %s missR %.0f missL %.0f | R %.2f %.2f %.2f L %.2f %.2f %.2f j13 %.2f %.2f %.2f B %.2f %.2f %.2f hip %.2f %.2f %.2f\n",t,w,handgun?"handgun":"long",
                rv_length(rv_sub(r12,hold)),rv_length(rv_sub(l19,p)),LOC(r12),LOC(l19),LOC(mz),
                rv_dot(B,side),rv_dot(B,up),rv_dot(B,fwd),LOC(r_joint(rig,j->torso)));
            #undef LOC
        }
    }
    #undef AT
}

// diagnostic (RDA_OSSOS=1): clip channels ([ritmo]) and the final pose of every joint ([ossos]), each frame;
// world units x 260, Y down. Feet: joints 29 and 32 (ankles); legs 26..32; arms 7..13 and 14..20.
static void ossos_grava(const PlayerRig* rig, unsigned mode)
{
    fprintf(stderr,"[ritmo] v%lu",g_vsync_count); for (int k=0;k<3;++k) { const uint32_t b=g_jogador+3128+76*k; fprintf(stderr," c%d %x/%u %.2f t%.1f",k,rd32(b+24),rd32(b+28),clip_clock.rate[k],guest_float(b+32)); } fprintf(stderr," vel %.3f\n",locomotion.speed);
    fprintf(stderr,"[ossos] v%lu m%u clip %u t %.2f p %.4f %.4f %.4f yaw %.4f |",g_vsync_count,mode,rd32(g_jogador+5012),guest_float(g_jogador+3312),guest_float(g_jogador+80),guest_float(g_jogador+84),guest_float(g_jogador+88),guest_float(g_jogador+100));
    for (int i=0;i<rig->count;++i) { const RigVector j=r_joint(rig,i); fprintf(stderr," %.1f %.1f %.1f",j.x,j.y,j.z); }
    fprintf(stderr,"\n");
}
// test (RDA_POSE_GIRO=degrees): the whole finished pose turned about the hips, to see it from the side
static int pose_giro_teste(PlayerRig *rig)
{
    static float giro=-1e9f; if (giro<-1e8f) { const char* e=getenv("RDA_POSE_GIRO"); giro=e ? (float)atof(e)*0.0174533f : 0; }
    if (giro==0) return 0;
    r_rotate_branch(rig,0,rv(0,1,0),giro);
    for (int i=0;i<rig->count;++i) write_rig_bone(rig,i);
    shoulder_laser_clear();
    return 1;
}
// Follow the planted feet rather than a free-running walk oscillator. The native
// clips supply the rhythm even when the player changes speed or backs into a wall.
static struct {
    const RigLayout *layout;
    uint32_t player;
    unsigned long tick;
    float weight, stride, turn, pitch;
} gait;

static void gait_update(const PlayerRig *rig, int active, unsigned mode, float face)
{
    const RigLayout *j=rig->layout;
    const unsigned long gap=g_vsync_count-gait.tick;
    if (gait.player!=g_jogador || gait.layout!=j || gap>3 || !active) {
        memset(&gait,0,sizeof gait);
        gait.player=g_jogador; gait.layout=j;
    } else if (!gap) return;
    gait.tick=g_vsync_count;
    if (!active) return;
    const float speed=fminf(1,locomotion.speed/(mode ? 0.34f : 0.62f));
    const float drive=(shoulder_walk_dir || shoulder_strafe_dir) ? speed : 0;
    const float impulse=drive-gait.weight;
    gait.weight+=impulse*(impulse>0 ? 0.24f : 0.32f);
    const RigTransform hip=aim_hip_frame(rig);
    const RigVector feet=rv_sub(r_joint(rig,j==&bruce_rig ? 29 : 4),r_joint(rig,j==&bruce_rig ? 32 : 7));
    const RigVector step=r_rotate(hip.z,hip.y,sinf(face),cosf(face));
    const float stride=fmaxf(-1,fminf(1,rv_dot(feet,step)/(j->world_scale*5.0f)));
    gait.stride+=(drive*stride-gait.stride)*0.32f;
    gait.turn+=((mode ? locomotion.combat_lean : locomotion.turn_rate*3.0f)-gait.turn)*0.31f;
    gait.pitch+=(impulse-gait.pitch)*0.34f;
    if (!drive && gait.weight<0.005f && fabsf(gait.turn)<0.005f) gait.weight=gait.stride=gait.pitch=gait.turn=0;
}

static void gait_torso(PlayerRig *rig,float face,float aim)
{
    if (!gait.weight && !gait.turn) return;
    const RigLayout *j=rig->layout;
    const RigTransform hip=aim_hip_frame(rig);
    const float s=sinf(face), c=cosf(face);
    const RigVector forward=r_rotate(hip.z,hip.y,s,c), right=r_rotate(hip.x,hip.y,s,c);
    const float free_body=1-aim;
    const float twist=(j==&fongling_rig ? 0.042f : 0.052f)*gait.stride-0.10f*gait.turn;
    const float roll=free_body*(0.055f*gait.turn+0.017f*gait.stride);
    const float pitch=free_body*(0.024f*gait.weight+0.054f*gait.pitch);
    // Counter-rotate the neck so turning the shoulders does not whip the head.
    r_rotate_branch(rig,j->torso,hip.y,twist*(1-0.85f*aim));
    r_rotate_branch(rig,j->neck,hip.y,-twist*(0.64f-0.50f*aim));
    if (free_body>0) {
        r_rotate_branch(rig,j->torso,right,pitch);
        r_rotate_branch(rig,j->torso,forward,roll);
        r_rotate_branch(rig,j->neck,forward,-0.70f*roll);
        r_rotate_branch(rig,j->neck,right,-0.65f*pitch);
    }
}

// A soft horizontal contact constraint. Use ankle height, not a fixed frame
// number: changing weapons or reversing direction can change the active clip.
static int gait_contacts(PlayerRig *rig, int active)
{
    static struct { const RigLayout *layout; unsigned long tick; uint32_t player;
                    RigVector previous[2], offset[2]; } feet;
    const RigLayout *j=rig->layout;
    if (!active || rd32(g_jogador+7440) || !clip_natural(rd32(g_jogador+5012))) {
        feet.layout=NULL;
        return 0;
    }
    const int continuous=feet.layout==j && feet.player==g_jogador && g_vsync_count-feet.tick==1;
    feet.layout=j; feet.player=g_jogador; feet.tick=g_vsync_count;
    const float scale=j->world_scale;
    int changed=0;
    for (int side=0;side<2;side++) {
        const int hip=j->legs+1+3*side, knee=hip+1, ankle=hip+2;
        if (rig->parent[knee]!=hip || rig->parent[ankle]!=knee) continue;
        const RigVector h=r_joint(rig,hip), k=r_joint(rig,knee), a=r_joint(rig,ankle);
        RigVector delta=rv_sub(feet.previous[side],a);
        feet.previous[side]=a;
        if (!continuous || fabsf(delta.y)>scale || rv_length(delta)>scale*1.6f) {
            feet.offset[side]=rv(0,0,0);
            continue;
        }
        delta.y=0;
        const float height=(r_joint(rig,0).y-a.y)/scale;
        const float contact=r_ease((1.62f-height)/0.74f)*(1-r_ease((rv_length(delta)/scale-0.38f)/0.43f));
        RigVector offset=rv_add(rv_scale(feet.offset[side],0.57f+0.39f*contact),rv_scale(delta,0.83f*contact));
        const float length=rv_length(offset);
        if (length>0.64f*scale) offset=rv_scale(offset,0.64f*scale/length);
        feet.offset[side]=offset;
        if (length<0.5f) continue;
        const float u=rv_length(rv_sub(k,h)), l=rv_length(rv_sub(a,k));
        const RigVector target=rv_add(a,offset), line=rv_sub(target,h);
        const float d=rv_length(line);
        if (d<fabsf(u-l)+1 || u<1 || l<1) continue;
        const RigVector dir=rv_scale(line,1/d);
        const RigVector pole=r_across(rv_sub(k,h),rv_unit(rv_sub(a,h)));
        const RigVector bend=r_across(pole,dir);
        if (rv_dot(bend,bend)<0.9f) continue;
        const float reach=fminf(d,u+l-0.1f);
        const float along=(u*u-l*l+reach*reach)/(2*reach);
        const RigVector thigh=rv_add(rv_scale(dir,along),rv_scale(bend,sqrtf(fmaxf(0,u*u-along*along))));
        RigTransform shoe=rig->world[ankle];
        r_turn_branch(rig,hip,rv_sub(k,h),thigh,1);
        r_turn_branch(rig,knee,rv_sub(r_joint(rig,ankle),r_joint(rig,knee)),rv_sub(rv_scale(dir,reach),thigh),1);
        // Preserve the authored foot roll and the original lengths of both bones.
        shoe.t=rv_sub(r_joint(rig,ankle),r_transform(shoe,rig->bind[ankle]));
        rig->world[ankle]=shoe;
        changed=1;
    }
    return changed;
}

static void pose_finish(Ctx *c)
{
    if (!g_shoulder_aim || c->r[31].uw!=0x1778D4 || !shoulder_pose_header || c->r[4].uw!=g_jogador+512) return;
    const uint32_t hdr=shoulder_pose_header;
    shoulder_pose_header=0;
    const uint32_t matrix=PLAYER_SKIN_MATRICES;
    {   static int lg=-1; static uint32_t seen_header, seen_count; if (lg<0) lg=getenv("RDA_RIG_LOG")!=NULL;
        if (lg && ok_end(hdr) && (hdr!=seen_header || rd32(hdr+36)!=seen_count)) {
            const uint32_t n=rd32(hdr+36), par=hdr+rd32(hdr+52), bi=hdr+rd32(hdr+44);
            seen_header=hdr; seen_count=n;
            fprintf(stderr,"[rig] v%lu hdr %08x joints %u char %08x clip %u\n",g_vsync_count,hdr,n,rd32(0x2DE130+0x3C),rd32(g_jogador+5012));
            for (uint32_t i=0;i<n && i<64 && ok_end(bi+8*i+6);++i)
                fprintf(stderr,"[rig] j%u p%d bind %d %d %d\n",i,(int8_t)rd8(par+i),(int16_t)rd16(bi+8*i),(int16_t)rd16(bi+8*i+2),(int16_t)rd16(bi+8*i+4));
        } }
    if (!ok_end(hdr)) return;
    const uint32_t count=rd32(hdr+36);
    const RigLayout *j=count==BRUCE_JOINTS ? &bruce_rig : count==FONGLING_JOINTS ? &fongling_rig : NULL;
    if (!j) return;
    const unsigned mode = rd32(g_jogador+5208);
    const int moving = locomotion.player == g_jogador && g_vsync_count-locomotion.frame <= 2;
    const float face = moving ? locomotion.pose_yaw : 0;
    const float reload_lowered_t = mode == 0 ? mod_recarga_progresso() : -1;
    static int ossos=-1; if (ossos<0) ossos=getenv("RDA_OSSOS")!=NULL;   // diagnostic: joints per frame (ossos_grava)
    const int controlled=moving && g_vsync_count-g_pc_em_jogo_vs<=3 && mode<=3;
    const int gait_active=controlled && reload_lowered_t<0 && (shoulder_walk_dir || shoulder_strafe_dir || gait.weight || gait.turn);
    if (mode == 0 && face == 0 && reload_lowered_t < 0 && !ossos && !gait_active) return;
    const uint32_t parents=hdr+rd32(hdr+52), bind=hdr+rd32(hdr+44);
    if (!ok_end(parents+count-1) || !ok_end(bind+count*8-1)) return;
    PlayerRig rig;
    rig.layout=j;
    rig.count=j->count;
    for (int i=0;i<rig.count;++i) {
        const uint32_t m=matrix+64*i;
        rig.world[i]=(RigTransform){rig_vector(m),rig_vector(m+16),rig_vector(m+32),rig_vector(m+48)};
        const uint32_t b=bind+8*i;
        rig.bind[i]=rv((int16_t)rd16(b),(int16_t)rd16(b+2),(int16_t)rd16(b+4));
        rig.parent[i]=(int8_t)rd8(parents+i);
        if (rig.parent[i]>=i || rig.parent[i]<-1) return;
    }
    gait_update(&rig,controlled && reload_lowered_t<0,mode,face);
    if (ossos && mode == 0 && face == 0 && reload_lowered_t < 0 && !gait_active) { ossos_grava(&rig,mode); return; }
    if (mode == 0) {
        if (face != 0) r_rotate_branch(&rig,0,rv(0,1,0),face);
        gait_contacts(&rig,gait_active);
        if (gait_active) gait_torso(&rig,face,0);
        if (reload_lowered_t >= 0) reload_lowered(&rig,reload_lowered_t,face,0);
        if (pose_giro_teste(&rig)) return;
        if (ossos) ossos_grava(&rig,mode);
        for (int i=0;i<rig.count;++i) write_rig_bone(&rig,i);
        return;
    }
    if (rig.parent[j->r_elbow]!=j->r_shoulder || rig.parent[j->l_elbow]!=j->l_shoulder) return;
    const float raise=r_ease(rd32(g_jogador+5212)/8.0f);
    const float draw_turn=controlled && mode==2 ? locomotion.draw_yaw*(1-raise) : 0;
    if (draw_turn!=0) r_rotate_branch(&rig,0,rv(0,1,0),draw_turn);
    // aiming diagonals: the pelvis and legs (joint 26 and below) turn toward the step, the torso keeps the aim
    int legs_turned = moving && locomotion.legs_yaw != 0 && rig.count > 32 && rig.parent[j->legs] == 0;
    if (legs_turned) r_rotate_branch(&rig,j->legs,rv(0,1,0),locomotion.legs_yaw);
    if (gait_contacts(&rig,controlled && mode==1)) legs_turned=1;
    const RigVector right=view_right();
    const RigVector direction=g_vsync_count-shoulder_target_frame<=1 && g_vsync_count>2 ? shoulder_camera_ray : view_forward();
    const float size=j->world_scale;
    // Reload: the game's own reload animation (magazine out, a new one from the belt, slide) plays instead of
    // the aim layer, which eases out over the first tenth of the reload and back in over its last fifth. The
    // aim layer over it lowered the pistol to the chest with the support hand hanging open (no magazine).
    const float reload_now=shoulder_reload();
    static int reload_ik=-1; if (reload_ik<0) reload_ik=getenv("RDA_RELOAD_IK")!=NULL;   // (test: the old layered reload)
    const float native_reload=reload_ik||reload_now<=0 ? 0 : r_ease(reload_now/0.10f)*(1-r_ease((reload_now-0.80f)/0.20f));
    // The port's reload (mods.c, also while aiming): the aim layer gives way to it over its first eighth and
    // comes back over its last seventh, so the pistol leaves the aim, reloads in front of the chest and returns.
    const float port_reload=mod_recarga_progresso();
    const float port_weight=port_reload>=0 ? reload_aim_weight(port_reload) : 0;
    const float amount=raise*(1-native_reload)*(1-port_weight);
    if (amount<=0.001f) {
        // The torso layer stays on through the port's reload: switched off here, the torso snapped to the raw
        // side-step clip (turned away from the aim) for the middle of the reload, and the hands' targets in
        // front of the chest swung with it.
        if (port_reload>=0) { aim_upper_body(&rig,1); reload_lowered(&rig,port_reload,0,1); }
        if (pose_giro_teste(&rig)) return;
        for (int i=0;i<rig.count;++i)
            if (draw_turn!=0 || (port_reload>=0 && r_inherits(&rig,i,j->torso)) || (legs_turned && r_inherits(&rig,i,j->legs))) write_rig_bone(&rig,i);
        if (ossos) ossos_grava(&rig,mode);
        if (reload_now>0 || port_reload>=0) shoulder_laser_clear();
        return;
    }
    const unsigned weapon_id=shoulder_weapon();
    const int shotgun=weapon_id==WEAPON_SHOTGUN;
    const int assault=weapon_id==WEAPON_ASSAULT;
    const int grenade=weapon_id==WEAPON_GRENADE;
    const AimWeaponMesh *mesh=r_weapon_mesh(&rig,weapon_id);
    const int fongling_shotgun=shotgun && j==&fongling_rig && mesh;
    const int particle=j==&fongling_rig && weapon_id==WEAPON_PARTICLE;
    const int custom_recoil=shotgun || assault || grenade || particle;
    const unsigned long shot_age=g_vsync_count-shoulder_recoil_frame;
    const int shot_active=shoulder_recoil_frame && shoulder_shot_player==g_jogador && shoulder_shot_weapon==weapon_id;
    const float recoil=shot_active && shot_age<10 ? 1-r_ease(shot_age/10.0f) : 0;
    const unsigned recoil_frames=assault ? 19 : grenade ? 27 : 23;
    const int cycling=custom_recoil && shot_active && shot_age<recoil_frames && reload_now<=0 && port_reload<0;
    const AimWeaponRecoil cycle=cycling ? aim_weapon_recoil(weapon_id,(float)shot_age,shoulder_rifle_burst) : (AimWeaponRecoil){0};
    const float reload=shoulder_reload();
    const float lower=r_ease(reload/0.28f)*(1-r_ease((reload-0.65f)/0.35f));
    const float release=r_ease((reload-0.12f)/0.25f)*(1-r_ease((reload-0.43f)/0.37f));
    aim_upper_body(&rig,recoil>0 || cycling || reload>0 || port_reload>=0);
    if (controlled && reload<=0 && port_reload<0) gait_torso(&rig,draw_turn,raise);
    {   // diagnostic: RDA_SEM_IK_BRACO=1 shows the game's own aim pose (no arm IK); RDA_POSE_DUMP=1 logs it
        static int semik=-1, dump=-1; if (semik<0) { semik=getenv("RDA_SEM_IK_BRACO")!=NULL; dump=getenv("RDA_POSE_DUMP")!=NULL; }
        if (dump && aim_rest.still==40) {
            const RigTransform f=aim_hip_frame(&rig);
            const uint32_t inv=rd32(0x002DE16C);
            fprintf(stderr,"[posedump] weapon %u\n",ok_end(inv+20)?rd32(inv+20):99);
            for (int i=0;i<rig.count;++i) {
                const RigVector j=aim_to_local(f,rv_sub(r_joint(&rig,i),f.t));
                const RigTransform w=rig.world[i];
                const RigVector x=aim_to_local(f,w.x), y=aim_to_local(f,w.y), z=aim_to_local(f,w.z);
                fprintf(stderr,"[posedump] j%d p%d bind %.0f %.0f %.0f pos %.1f %.1f %.1f X %.3f %.3f %.3f Y %.3f %.3f %.3f Z %.3f %.3f %.3f\n",i,rig.parent[i],
                        rig.bind[i].x,rig.bind[i].y,rig.bind[i].z,j.x,j.y,j.z,x.x,x.y,x.z,y.x,y.y,y.z,z.x,z.y,z.z);
            }
            const RigVector d=aim_to_local(f,direction);
            fprintf(stderr,"[posedump] dir %.3f %.3f %.3f\n",d.x,d.y,d.z);
        }
        if (semik) {
            for (int i=0;i<rig.count;++i) if (r_inherits(&rig,i,j->torso) || (legs_turned && r_inherits(&rig,i,j->legs))) write_rig_bone(&rig,i);
            shoulder_laser_clear();
            return;
        }
    }
    const int launcher=grenade && mesh;
    const int handgun=!launcher && weapon_pistol_grip(weapon_id);
    const RigVector upright=rv(direction.x,0,direction.z);
    const RigVector down=r_across(rv(0,1,0),direction);
    const float lean = moving ? locomotion.combat_lean : 0;
    if (lean != 0) r_rotate_branch(&rig,j->torso,rv_unit(upright),lean*amount*0.065f);
    r_turn_branch(&rig,j->torso,upright,direction,amount*0.43f);
    // The stored aim supplies the support wrist's position and orientation relative to the weapon hand.
    int native_grip=0; RigVector grip_d=rv(0,0,0), grip_z=rv(0,0,1), grip_y=rv(0,1,0), grip_down=rv(0,1,0);
    if (!handgun && aim_rest.idx>=0 && rig.count>19) {
        const AimPose *a=&aim_rest.poses[aim_rest.idx];
        const RigTransform h=a->rel[j->r_wrist], s=a->rel[j->l_wrist];
        const RigVector p12=rv_add(h.t,r_transform(h,rig.bind[j->r_wrist])), p19=rv_add(s.t,r_transform(s,rig.bind[j->l_wrist]));
        const RigVector d=rv_sub(p19,p12);
        const float lx=rv_dot(h.x,h.x), ly=rv_dot(h.y,h.y), lz=rv_dot(h.z,h.z);
        if (lx>1e-6f && ly>1e-6f && lz>1e-6f && rv_dot(d,d)>size*size*0.25f) {
            #define TO12(v) rv(rv_dot(h.x,(v))/lx,rv_dot(h.y,(v))/ly,rv_dot(h.z,(v))/lz)
            grip_d=TO12(d); grip_z=TO12(s.z); grip_y=TO12(s.y); grip_down=TO12(rv(0,1,0));
            #undef TO12
            native_grip=1;
        }
    }
    // ---- long guns: shouldered (2026-12-06) ----
    // The game aims in first person, so its own aim pose holds a long gun low in front of the belly (hidden from
    // behind). Before, the port pushed the weapon hand out along the aim like a pistol: the stock floated in
    // front of the chest, the shotgun sat at chest height and the arms looked thrown forward. Now the stock sits
    // in the pocket of the right shoulder: the shoulders turn so the left one leads (a bladed rifle stance), the
    // weapon hand sits a stock's length in front of the shoulder, just under the bore, with the elbow out, and
    // the support hand holds the fore-end where the native pose holds it. The head stays on the target.
    // (The shotgun has a pistol grip and no stock: the back of its receiver rests against the chest under the
    // collarbone, the weapon up at chin height.) Numbers in shoulder widths; RDA_OMBRO="blade,in,down,length,
    // drop,head,hand_up,hand_left" overrides them (tests).
    static float sh_cfg[8]={0.62f,0.16f,-0.02f,0.56f,0.10f,0.14f,-0.09f,0.02f};
    {   static int lido; if (!lido) { lido=1; const char* e=getenv("RDA_OMBRO");
            if (e) sscanf(e,"%f,%f,%f,%f,%f,%f,%f,%f",&sh_cfg[0],&sh_cfg[1],&sh_cfg[2],&sh_cfg[3],&sh_cfg[4],&sh_cfg[5],&sh_cfg[6],&sh_cfg[7]); } }
    const int shouldered=(shotgun || assault || launcher) && rig.parent[j->neck]==j->torso && rig.parent[j->head]==j->neck;
    if (shouldered) {
        const RigVector fwd_flat=rv_unit(upright);
        RigVector right_flat=rv_unit(rv(right.x,0,right.z));
        const RigVector line=rv_sub(r_joint(&rig,j->r_shoulder),r_joint(&rig,j->l_shoulder));
        const RigVector line_flat=rv(line.x,0,line.z);
        if (rv_dot(line_flat,line_flat)>1e-6f) {
            const RigVector a=rv_unit(line_flat);
            const float blade=launcher ? 0.43f : fongling_shotgun ? 0.46f : sh_cfg[0];
            const RigVector b=rv_unit(rv_sub(rv_scale(right_flat,cosf(blade)),rv_scale(fwd_flat,sinf(blade))));
            const float ang=atan2f(rv_dot(rv(0,1,0),rv_cross(a,b)),rv_dot(a,b));
            const RigVector look=rv_sub(r_joint(&rig,j->head),r_joint(&rig,j->neck));
            r_rotate_branch(&rig,j->torso,rv(0,1,0),ang*amount);
            // the head turned with the shoulders: back onto the aim, with its own tilt toward the stock
            const RigVector look_now=rv_sub(r_joint(&rig,j->head),r_joint(&rig,j->neck));
            r_turn_branch(&rig,j->neck,look_now,look,amount);
        }
        r_rotate_branch(&rig,j->neck,rv_unit(upright),(launcher ? 0.07f : sh_cfg[5])*amount);
    }
    if ((shouldered || particle) && cycling) {
        const RigVector axis=rv_cross(down,direction);
        const float tilt=cycle.torso*amount;
        r_rotate_branch(&rig,j->torso,axis,tilt);
        r_rotate_branch(&rig,j->neck,axis,-0.75f*tilt);
    }
    const RigVector right_shoulder=r_joint(&rig,j->r_shoulder), left_shoulder=r_joint(&rig,j->l_shoulder);
    const float shoulder_w=rv_length(rv_sub(right_shoulder,left_shoulder));
    const RigVector grip_base=rv_add(right_shoulder,rv_scale(rv_add(rv_scale(right,-0.50f),
                              rv_scale(down,0.20f+0.65f*lower)),size));
    // Include the animated weapon joint when translating its measured axes into wrist space.
    if (fongling_shotgun) {
        // The native low-ready wrist folds behind her torso when raised. Place it below the pump's near edge.
        const RigVector pump_wrist=r_point(rig.world[j->weapon],rv(-3118,-3689,-522));
        grip_d=r_to_frame(rig.world[j->r_wrist],rv_sub(pump_wrist,r_joint(&rig,j->r_wrist)));
    } else if (!handgun && mesh && (!native_grip || launcher)) grip_d=mesh->foregrip;
    const int foregrip=native_grip || (!handgun && mesh);
    const RigVector bind_bore=rv_unit(mesh ? r_mesh_axis(&rig,mesh->bore) : handgun ? rv(-314,62,-153) :
        native_grip ? grip_d : rv_sub(rig.bind[j->weapon],rig.bind[j->r_wrist]));
    const RigVector bind_down=r_across(mesh ? r_mesh_axis(&rig,mesh->down) : handgun ? rv_cross(bind_bore,rv(-7,-36,-1)) :
        native_grip ? grip_down : rv(0,1,0),bind_bore);
    const RigVector bind_right=rv_cross(bind_down,bind_bore);
    if (foregrip) { long_gun.bore=bind_bore; long_gun.down=bind_down; long_gun.grip=rv_length(grip_d); long_gun.weapon=weapon_id; long_gun.layout=j; }
    // Where the laser starts. The Silencer Handgun (slot 3): the end of the silencer, about as long again as the
    // pistol; the Magnum (slot 4): its longer barrel. Long guns: the end of the barrel, measured along the bore
    // from the weapon hand in multiples of the hand-to-fore-end distance (RDA_CANO="k,height" tests).
    static float cano[2]={1.62f,170.0f};
    {   static int lido; if (!lido) { lido=1; const char* e=getenv("RDA_CANO"); if (e) sscanf(e,"%f,%f",&cano[0],&cano[1]); } }
    const RigVector muzzle_bind=mesh ? mesh->muzzle :
        handgun ? rv_add(rv(-2217,-3541,-622),rv_scale(bind_bore,weapon_id==3 ? 640.0f : weapon_id==WEAPON_MAGNUM ? 170.0f : 0.0f)) :
        native_grip ? rv_add(rig.bind[j->r_wrist],rv_add(rv_scale(bind_bore,cano[0]*rv_length(grip_d)),rv_scale(bind_down,-cano[1]))) :
        rv_add(rig.bind[j->weapon],rv_scale(rv_add(rv_scale(bind_right,0.64f),
                       rv_add(rv_scale(bind_down,-0.33f),rv_scale(bind_bore,0.75f))),size));
    const RigVector muzzle_offset=rv_scale(mesh ? r_to_frame(rig.world[j->r_wrist],
        rv_sub(r_point(rig.world[j->weapon],muzzle_bind),r_joint(&rig,j->r_wrist))) : rv_sub(muzzle_bind,rig.bind[j->r_wrist]),1/size);
    const RigVector aim_offset=rv(rv_dot(muzzle_offset,bind_right),rv_dot(muzzle_offset,bind_down),
        mesh ? rv_dot(muzzle_offset,bind_bore) : 0);
    const RigVector support_grip=handgun ? rv(-0.71f,-0.35f,0.03f) : rv(-0.82f,0.75f,0.13f);
    const RigVector support_local=rv_add(support_grip,rv_scale(rv(-0.65f,1.35f,-0.85f),release));
    const float right_range=r_arm_reach(&rig,j->r_shoulder,j->r_elbow,j->r_wrist)*0.95f;
    const float left_range=r_arm_reach(&rig,j->l_shoulder,j->l_elbow,j->l_wrist)*0.96f;
    // The Magnum kicks harder than the 9 mm: more muzzle flip and the arms give more.
    const int magnum=handgun && weapon_id==WEAPON_MAGNUM;
    const float max_travel=r_wrist_travel(grip_base,right_shoulder,direction,right_range);
    const float retract=((custom_recoil ? cycle.retract : (magnum ? 0.62f : 0.34f)*recoil)+1.45f*lower+0.04f*fabsf(lean))*size;
    const float pitch=0.22f*lower+(custom_recoil ? cycle.pitch :
        -(magnum ? 0.34f : shouldered ? 0.20f : 0.12f)*recoil);
    const float roll=0.30f*lower+cycle.roll;
    const RigVector extended=rv_add(grip_base,rv_scale(direction,fmaxf(0,max_travel-retract)));
    const RigTransform estimate=r_weapon_aim(rv_scale(extended,1/size),direction,aim_offset,pitch,roll);
    const RigVector support_offset=foregrip ? rv_scale(estimate.z,rv_length(grip_d)) : rv_scale(r_transform(estimate,support_local),size);
    const float travel=fminf(max_travel,
        r_wrist_travel(rv_add(grip_base,support_offset),left_shoulder,direction,left_range));
    RigVector desired=rv_add(grip_base,rv_scale(direction,fmaxf(0,travel-retract)));
    RigVector right_pole=rv_add(rv_scale(right,0.68f),down);
    if (shouldered && shoulder_w>1) {
        // the stock in the shoulder pocket (a little inside the joint and below it); the kick pushes the
        // shoulder back
        const float inward=fongling_shotgun ? 0.04f : sh_cfg[1];
        const RigVector pocket=rv_add(right_shoulder,rv_add(rv_scale(right,-inward*shoulder_w),rv_scale(down,sh_cfg[2]*shoulder_w)));
        const float reach=launcher ? 0.63f : sh_cfg[3];
        const float drop=launcher ? 0.26f : fongling_shotgun ? 0.19f : sh_cfg[4];
        desired=rv_add(pocket,rv_add(rv_scale(direction,(reach-cycle.tuck)*shoulder_w),rv_scale(down,drop*shoulder_w)));
        desired=r_soft_reach(&rig,j->r_shoulder,j->r_elbow,j->r_wrist,desired);
        right_pole=rv_add(rv_scale(right,0.60f),rv_scale(down,0.80f));   // elbow out and down (not a chicken wing)
    }
    if (particle) {
        // Its large receiver needs clearance beside the head and the camera.
        const RigVector clearance=rv_add(rv_scale(right,0.28f*shoulder_w),rv_scale(down,0.34f*shoulder_w));
        desired=r_soft_reach(&rig,j->r_shoulder,j->r_elbow,j->r_wrist,rv_add(desired,clearance));
    }
    // A compact arc through the chest on draw and return. Both hands follow
    // the same wrist frame. The offset and its velocity vanish at the endpoints.
    if ((mode==2 || mode==3) && !cycling && reload<=0 && port_reload<0) {
        const float arc=4*raise*(1-raise);
        const float tuck=shouldered ? 0.13f : 0.21f;
        desired=rv_add(desired,rv_scale(rv_sub(rv_scale(down,mode==2 ? 0.09f : 0.14f),
                                              rv_scale(direction,tuck)),arc*shoulder_w));
    }
    {   static int lg=-1; if (lg<0) lg=getenv("RDA_ARM_LOG")!=NULL;
        if (lg && (g_vsync_count%10)==0) fprintf(stderr,"[arm] mode %u lean %.3f max %.1f travel %.1f retract %.1f aimw %.2f sh %.0f,%.0f,%.0f lsh %.0f,%.0f,%.0f\n",
            mode,lean,max_travel,travel,retract,aim_rest.weight,right_shoulder.x,right_shoulder.y,right_shoulder.z,left_shoulder.x,left_shoulder.y,left_shoulder.z); }
    r_aim_branch(&rig,j->r_shoulder,j->r_skin,j->r_elbow,j->r_wrist,desired,right_pole,amount);

    const RigVector dominant=r_joint(&rig,j->r_wrist);
    const RigTransform weapon=r_weapon_aim(rv_scale(dominant,1/size),direction,aim_offset,pitch,roll);
    r_hand_basis(&rig,j->r_wrist,bind_bore,bind_down,weapon.z,weapon.y,amount);

    // Solve both arms around the same grip. Only the support hand releases during a reload.
    RigVector support=foregrip ?
        rv_add(rv_add(dominant,r_transform(rig.world[j->r_wrist],grip_d)),rv_scale(r_transform(weapon,rv_scale(rv(-0.65f,1.35f,-0.85f),release)),size)) :
        rv_add(dominant,rv_scale(r_transform(weapon,support_local),size));
    if (shouldered && foregrip) {
        const RigVector bore=mesh ? rv_unit(r_transform(rig.world[j->weapon],mesh->bore)) : rv_unit(rv_sub(support,dominant));
        // The native wrist point leaves the hand hanging under the fore-end, a fist in the air: up onto it, so
        // the palm takes it from below and the fingers wrap round its right side.
        if (!fongling_shotgun) {
            const float support_up=launcher ? 0.015f : sh_cfg[6];
            support=rv_add(support,rv_add(rv_scale(weapon.y,-support_up*shoulder_w),rv_scale(weapon.x,-sh_cfg[7]*shoulder_w)));
        }
        // Out of the left arm's reach (a short-armed stance): the hand slides back along the fore-end rather
        // than reaching for a point in the air (at most a fifth of the way to the weapon hand).
        float slid=0;
        for (int k=0;k<6;++k) {
            const float n=rv_length(rv_sub(support,left_shoulder));
            if (n<=left_range*0.97f || slid>=0.20f*rv_length(grip_d)) break;
            const float step=fminf(n-left_range*0.97f,0.20f*rv_length(grip_d)-slid);
            support=rv_sub(support,rv_scale(bore,step)); slid+=step;
        }
        support=rv_sub(support,rv_scale(bore,shoulder_w*cycle.pump));
    }
    if (amount>0.95f && !cycling) { aim_grip.world=support; aim_grip.frame=g_vsync_count; }
    const RigVector left_pole=rv_add(down,rv_scale(right,fongling_shotgun ? 0.35f : shouldered ? -0.55f : -0.85f));
    r_aim_branch(&rig,j->l_shoulder,j->l_skin,j->l_elbow,j->l_wrist,support,left_pole,amount);
    const RigVector support_forward=fongling_shotgun ? rv(0.82f,-0.25f,0.51f) :
        launcher ? rv(0.94f,0.10f,0.33f) : handgun ? rv(0.03f,0.41f,0.91f) : rv(0.76f,0,0.65f);
    const RigVector support_down=fongling_shotgun ? rv(0.28f,-0.96f,0) :
        launcher ? rv(0.03f,-0.98f,0.17f) : handgun ? rv(0.99f,0.09f,-0.07f) : rv(0.63f,-0.78f,0);
    const RigVector support_axis=r_transform(weapon,rv_add(support_forward,rv_scale(rv(0.15f,0.37f,-0.35f),release)));
    if (native_grip && !shouldered)   // the support hand turned as in the native aim, relative to the weapon hand
        r_hand_basis(&rig,j->l_wrist,rv(0,0,1),rv(0,1,0),r_transform(rig.world[j->r_wrist],grip_z),r_transform(rig.world[j->r_wrist],grip_y),amount*(1-0.6f*release));
    else
    r_hand_basis(&rig,j->l_wrist,rv(0.89f,0,-0.45f),rv(0,1,0),
                 support_axis,r_transform(weapon,support_down),amount);
    if (amount>0.95f && !cycling) aim_grip_store(&rig,weapon_id);
    {   static int lg=-1; if (lg<0) lg=getenv("RDA_ARM_LOG")!=NULL;
        if (lg && (g_vsync_count%10)==5) {
            const RigVector s9=r_joint(&rig,j->r_shoulder),e10=r_joint(&rig,j->r_elbow),w12=r_joint(&rig,j->r_wrist),s17=r_joint(&rig,j->l_shoulder),e18=r_joint(&rig,j->l_elbow),w19=r_joint(&rig,j->l_wrist);
            const RigVector u1=rv_unit(rv_sub(e10,s9)),f1=rv_unit(rv_sub(w12,e10)),u2=rv_unit(rv_sub(e18,s17)),f2=rv_unit(rv_sub(w19,e18));
            fprintf(stderr,"[arm2] lean %.2f elbowR %.0f elbowL %.0f supportMiss %.0f reachL %.0f needL %.0f elbowL_up %.2f\n",lean,
                acosf(fmaxf(-1,fminf(1,rv_dot(u1,f1))))*57.3f,acosf(fmaxf(-1,fminf(1,rv_dot(u2,f2))))*57.3f,rv_length(rv_sub(w19,support)),
                left_range,rv_length(rv_sub(support,s17)),rv_dot(rv_unit(rv_sub(e18,rv_scale(rv_add(s17,w19),0.5f))),rv(0,-1,0)));
        } }
    if (port_reload>=0) reload_lowered(&rig,port_reload,0,1);
    if (pose_giro_teste(&rig)) return;
    for (int i=0;i<rig.count;++i) {
        if (!draw_turn && !r_inherits(&rig,i,j->torso) && !(legs_turned && r_inherits(&rig,i,j->legs))) continue;
        write_rig_bone(&rig,i);
    }
    if (ossos) ossos_grava(&rig,mode);
    shoulder_muzzle=rv_scale(r_point(rig.world[j->weapon],muzzle_bind),1/size);
    shoulder_muzzle_frame=g_vsync_count;
    if (reload>0 || port_reload>=0) shoulder_laser_clear();
    else {
        const int recoiling=mesh && (cycling || (!custom_recoil && recoil>0)) && fabsf(pitch)>0.001f;
        const RigVector bore=recoiling ? rv_unit(r_transform(rig.world[j->weapon],mesh->bore)) : rv(0,0,0);
        shoulder_calc_laser(shoulder_muzzle,bore,recoiling);
    }
}
