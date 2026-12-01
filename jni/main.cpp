#include <mod/aml.h>
#include <dlfcn.h>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <vector>

MYMOD("com.john.improvementgangs", "Improvement Gangs", "1.0", "John")

IAML* aml = nullptr;
void* hGTASA = nullptr;

enum ePedType : int {
    PEDTYPE_PLAYER1 = 0,
    PEDTYPE_PLAYER2 = 1,
    PEDTYPE_PLAYER_NETWORK = 2,
    PEDTYPE_PLAYER_UNUSED = 3,
    PEDTYPE_CIVMALE = 4,
    PEDTYPE_CIVFEMALE = 5,
    PEDTYPE_COP = 6,
    PEDTYPE_GANG1 = 7,  // Ballas
    PEDTYPE_GANG2 = 8,  // Grove Street Families
    PEDTYPE_GANG3 = 9,  // Los Santos Vagos
    PEDTYPE_GANG4 = 10, // San Fierro Rifa
    PEDTYPE_GANG5 = 11, // Da Nang Boys
    PEDTYPE_GANG6 = 12, // Mafia
    PEDTYPE_GANG7 = 13, // Mountain Cloud Triads
    PEDTYPE_GANG8 = 14, // Varrio Los Aztecas
    PEDTYPE_GANG9 = 15, // Gang 9
    PEDTYPE_GANG10 = 16 // Gang 10
};

struct CVector {
    float x, y, z;
};

typedef void (*CGame_Process_t)();
CGame_Process_t orig_CGame_Process = nullptr;

typedef void* (*FindPlayerPed_t)(int playerId);
typedef void (*SetPedAttackTarget_t)(void* ped, void* target);

struct CPool {
    uint8_t* m_pObjects;
    uint8_t* m_byteMap;
    int m_nSize;
    int m_nFirstFree;
};

CPool** ms_pPedPool = nullptr;
FindPlayerPed_t fnFindPlayerPed = nullptr;
SetPedAttackTarget_t fnSayAndAttack = nullptr;

#if defined(__aarch64__)
    constexpr uintptr_t OFFSET_PED_POS_PTR   = 0x18;
    constexpr uintptr_t OFFSET_PED_TYPE      = 0x7A0;
    constexpr uintptr_t OFFSET_PED_HEALTH    = 0x764;
    constexpr uintptr_t OFFSET_LAST_DAMAGER  = 0x998;
    constexpr int PED_STRUCT_SIZE            = 0xA90;
#else
    constexpr uintptr_t OFFSET_PED_POS_PTR   = 0x14;
    constexpr uintptr_t OFFSET_PED_TYPE      = 0x598;
    constexpr uintptr_t OFFSET_PED_HEALTH    = 0x540;
    constexpr uintptr_t OFFSET_LAST_DAMAGER  = 0x764;
    constexpr int PED_STRUCT_SIZE            = 0x7C4;
#endif

inline float GetDistance(const CVector& a, const CVector& b) {
    float dx = a.x - b.x;
    float dy = a.y - b.y;
    float dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

inline bool IsGangMember(int pedType) {
    return (pedType >= PEDTYPE_GANG1 && pedType <= PEDTYPE_GANG10);
}

inline CVector GetEntityPos(void* entity) {
    if (!entity) return {0.0f, 0.0f, 0.0f};
    uintptr_t matrixPtr = *reinterpret_cast<uintptr_t*>((uintptr_t)entity + OFFSET_PED_POS_PTR);
    if (matrixPtr) {
        return *reinterpret_cast<CVector*>(matrixPtr + 0x30);
    }
    return {0.0f, 0.0f, 0.0f};
}

inline int GetPedTypeSafe(void* ped) {
    if (!ped) return -1;
    return *reinterpret_cast<int*>((uintptr_t)ped + OFFSET_PED_TYPE);
}

inline float GetPedHealthSafe(void* ped) {
    if (!ped) return 0.0f;
    return *reinterpret_cast<float*>((uintptr_t)ped + OFFSET_PED_HEALTH);
}

inline void* GetLastDamagerSafe(void* ped) {
    if (!ped) return nullptr;
    return *reinterpret_cast<void**>((uintptr_t)ped + OFFSET_LAST_DAMAGER);
}

const CVector GROVE_STREET_CENTER = { 2495.0f, -1668.0f, 13.3f };
const float GROVE_TERRITORY_RADIUS = 180.0f;
const float GANG_ALERT_RADIUS = 35.0f;

static uint32_t frameCounter = 0;

void MakeGangAlert(void* victimPed, void* attackerPed, int gangType, const std::vector<void*>& activePeds) {
    if (!victimPed || !attackerPed || victimPed == attackerPed) return;

    void* playerPed = fnFindPlayerPed ? fnFindPlayerPed(0) : nullptr;

    // Grove Street (PEDTYPE_GANG2) nao reage em grupo quando o agressor e o CJ
    if (gangType == PEDTYPE_GANG2 && attackerPed == playerPed) {
        return;
    }

    CVector victimPos = GetEntityPos(victimPed);

    for (void* allyPed : activePeds) {
        if (!allyPed || allyPed == victimPed || allyPed == attackerPed) continue;
        if (GetPedHealthSafe(allyPed) <= 0.0f) continue;

        int allyType = GetPedTypeSafe(allyPed);
        if (allyType == gangType) {
            CVector allyPos = GetEntityPos(allyPed);
            if (GetDistance(victimPos, allyPos) <= GANG_ALERT_RADIUS) {
                *reinterpret_cast<void**>((uintptr_t)allyPed + OFFSET_LAST_DAMAGER) = attackerPed;
                if (fnSayAndAttack) {
                    fnSayAndAttack(allyPed, attackerPed);
                }
            }
        }
    }
}

void ProcessGroveTurfSkirmishes(const std::vector<void*>& activePeds) {
    void* playerPed = fnFindPlayerPed ? fnFindPlayerPed(0) : nullptr;
    if (!playerPed) return;

    CVector playerPos = GetEntityPos(playerPed);
    if (GetDistance(playerPos, GROVE_STREET_CENTER) > GROVE_TERRITORY_RADIUS) {
        return;
    }

    std::vector<void*> grovePeds;
    std::vector<void*> rivalPeds;

    for (void* ped : activePeds) {
        if (!ped || ped == playerPed || GetPedHealthSafe(ped) <= 0.0f) continue;
        int type = GetPedTypeSafe(ped);
        if (type == PEDTYPE_GANG2) {
            grovePeds.push_back(ped);
        } else if (type == PEDTYPE_GANG1 || type == PEDTYPE_GANG3) {
            rivalPeds.push_back(ped);
        }
    }

    for (void* rival : rivalPeds) {
        CVector rivalPos = GetEntityPos(rival);
        void* closestGrove = nullptr;
        float minDist = 45.0f;

        for (void* grove : grovePeds) {
            float d = GetDistance(rivalPos, GetEntityPos(grove));
            if (d < minDist) {
                minDist = d;
                closestGrove = grove;
            }
        }

        if (closestGrove) {
            *reinterpret_cast<void**>((uintptr_t)rival + OFFSET_LAST_DAMAGER) = closestGrove;
            *reinterpret_cast<void**>((uintptr_t)closestGrove + OFFSET_LAST_DAMAGER) = rival;
            if (fnSayAndAttack) {
                fnSayAndAttack(rival, closestGrove);
                fnSayAndAttack(closestGrove, rival);
            }
        }
    }
}

void Hook_CGame_Process() {
    orig_CGame_Process();

    frameCounter++;
    if (frameCounter % 15 != 0) return;
    if (!ms_pPedPool || !(*ms_pPedPool)) return;

    CPool* pool = *ms_pPedPool;
    std::vector<void*> activePeds;
    activePeds.reserve(64);

    for (int i = 0; i < pool->m_nSize; ++i) {
        if ((pool->m_byteMap[i] & 0x80) == 0) {
            void* ped = reinterpret_cast<void*>(pool->m_pObjects + (i * PED_STRUCT_SIZE));
            if (GetPedHealthSafe(ped) > 0.0f) {
                activePeds.push_back(ped);
            }
        }
    }

    for (void* ped : activePeds) {
        int pedType = GetPedTypeSafe(ped);
        if (IsGangMember(pedType)) {
            void* damager = GetLastDamagerSafe(ped);
            if (damager && GetPedHealthSafe(damager) > 0.0f) {
                MakeGangAlert(ped, damager, pedType, activePeds);
            }
        }
    }

    if (frameCounter % 60 == 0) {
        ProcessGroveTurfSkirmishes(activePeds);
    }
}

extern "C" __attribute__((visibility("default"))) void OnModLoad() {
    uintptr_t libAddr = aml->GetLib("libGTASA.so");
    hGTASA = dlopen("libGTASA.so", RTLD_LAZY);
    if (!libAddr || !hGTASA) return;

    ms_pPedPool = reinterpret_cast<CPool**>(aml->GetSym(hGTASA, "_ZN6CPools11ms_pPedPoolE"));
    fnFindPlayerPed = reinterpret_cast<FindPlayerPed_t>(aml->GetSym(hGTASA, "_Z13FindPlayerPedi"));
    fnSayAndAttack = reinterpret_cast<SetPedAttackTarget_t>(aml->GetSym(hGTASA, "_ZN4CPed22SetPedAttackTargetEasyEP7CEntity"));

    if (!fnSayAndAttack) {
        fnSayAndAttack = reinterpret_cast<SetPedAttackTarget_t>(aml->GetSym(hGTASA, "_ZN10CPedDamage19ComputeDamageResponseEP4CPedP7CEntityib"));
    }

    void* symGameProcess = reinterpret_cast<void*>(aml->GetSym(hGTASA, "_ZN5CGame7ProcessEv"));
    if (symGameProcess) {
        aml->Hook(symGameProcess, (void*)Hook_CGame_Process, (void**)&orig_CGame_Process);
    }
}

