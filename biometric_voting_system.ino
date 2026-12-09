/*
 * Fingerprint-Based Biometric Voting System
 * (Low-SRAM + Poll End w/ Admin Reset + Auto/Manual Sleep Mode)
 * Board: Arduino Uno R3
 *
 * Pin Mapping:
 *   D2  -> R307S TXD (Green wire)  [SoftwareSerial RX]
 *   D3  -> R307S RXD (Yellow wire) [SoftwareSerial TX]
 *   D8  -> Push Button A (Candidate A / Menu A)
 *   D9  -> Push Button B (Candidate B / Menu B)
 *   D10 -> Push Button C (Candidate C / Menu C / Hold 1s to Exit Admin)
 *   D11 -> Piezo Buzzer (+ to D11, - to GND)
 *   A4  -> I2C LCD SDA
 *   A5  -> I2C LCD SCL
 *
 * First-Time Setup / Clearing Old Fingerprints:
 *   Open Serial Monitor (9600 baud) and send: WIPEALL
 */

#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <Adafruit_Fingerprint.h>
#include <SoftwareSerial.h>
#include <EEPROM.h>

// ---------------- Pin Definitions ----------------
#define FP_RX_PIN      2
#define FP_TX_PIN      3
#define BTN_A_PIN      8
#define BTN_B_PIN      9
#define BTN_C_PIN      10
#define BUZZER_PIN     11

// ---------------- Constants ----------------
#define ADMIN_ID           1
#define MIN_VOTER_ID       2
#define MAX_VOTER_ID       127
#define VOTE_TIMEOUT_MS    10000UL
#define ADMIN_TIMEOUT_MS   15000UL
#define VERIFY_TIMEOUT_MS  12000UL
#define SLEEP_TIMEOUT_MS   60000UL  // 60s idle in Voting Mode -> Sleep Mode
#define HOLD_EXIT_MS       900UL
#define IDLE_POLL_MS       150UL

// EEPROM Memory Map (ATmega328P has 1024 bytes)
#define EEPROM_MAGIC       0x5650  // "VP" signature
#define ADDR_MAGIC         0       // 2 bytes
#define ADDR_VOTES_A       2       // 2 bytes
#define ADDR_VOTES_B       4       // 2 bytes
#define ADDR_VOTES_C       6       // 2 bytes
#define ADDR_VOTED_BASE    10      // 128 bytes (10..137)
#define ADDR_ENROLLED_BASE 140     // 128 bytes (140..267)

// ---------------- Modes ----------------
enum SystemMode {
  MODE_VOTING,
  MODE_SLEEP,
  MODE_POLL_ENDED,
  MODE_ADMIN_MENU,
  MODE_RESULTS,
  MODE_REGISTER,
  MODE_RESET_MENU
};

// ---------------- Globals ----------------
SoftwareSerial fpSerial(FP_RX_PIN, FP_TX_PIN);
Adafruit_Fingerprint finger(&fpSerial);
LiquidCrystal_I2C *lcd = nullptr;

SystemMode currentMode = MODE_VOTING;
uint16_t votesA = 0, votesB = 0, votesC = 0;
unsigned long votingIdleStart = 0;

// Bitmasks: 128 voters stored in 16 bytes each instead of 128 bytes
uint8_t hasVotedBits[16];
uint8_t enrolledBits[16];

// ---------------- Forward Declarations ----------------
void enterVotingMode();
void enterSleepMode();
void enterPollEndedMode();
void enterAdminMenu();
void checkSerialCommands();

// ---------------- Bitmask & Tally Helpers ----------------
bool getBit(const uint8_t *arr, uint16_t idx) {
  if (idx >= 128) return false;
  return (arr[idx >> 3] & (uint8_t)(1U << (idx & 7))) != 0;
}

void setBit(uint8_t *arr, uint16_t idx, bool val) {
  if (idx >= 128) return;
  if (val) arr[idx >> 3] |= (uint8_t)(1U << (idx & 7));
  else     arr[idx >> 3] &= (uint8_t)~(1U << (idx & 7));
}

// Counts registered voters only (IDs 2..127, excluding Admin #1)
uint16_t countRegisteredVoters() {
  uint16_t count = 0;
  for (uint16_t id = MIN_VOTER_ID; id <= MAX_VOTER_ID; id++) {
    if (getBit(enrolledBits, id)) count++;
  }
  return count;
}

uint16_t countVotesCast() {
  return votesA + votesB + votesC;
}

bool isPollingComplete() {
  uint16_t reg = countRegisteredVoters();
  return (reg > 0 && countVotesCast() >= reg);
}

void formatResultsLines(char *line0, size_t s0, char *line1, size_t s1) {
  uint16_t total = countVotesCast();
  snprintf_P(line0, s0, PSTR("A:%u B:%u C:%u"), votesA, votesB, votesC);

  const char *lead = "Tie";
  if (votesA > votesB && votesA > votesC) lead = "A";
  else if (votesB > votesA && votesB > votesC) lead = "B";
  else if (votesC > votesA && votesC > votesB) lead = "C";
  if (total == 0) lead = "-";

  snprintf_P(line1, s1, PSTR("Tot:%u Lead:%s"), total, lead);
}

// ---------------- Buzzer & LCD Helpers ----------------
void beep(uint16_t freq, uint16_t durationMs) {
  tone(BUZZER_PIN, freq, durationMs);
  delay(durationMs + 20);
  noTone(BUZZER_PIN);
}

void beepSuccess() {
  beep(1800, 90);
  beep(2400, 120);
}

void beepError() {
  beep(450, 280);
}

void lcdShow(const __FlashStringHelper *line0, const __FlashStringHelper *line1) {
  if (lcd == nullptr) return;
  lcd->clear();
  lcd->setCursor(0, 0);
  lcd->print(line0);
  lcd->setCursor(0, 1);
  lcd->print(line1);
}

void lcdShow(const char *line0, const __FlashStringHelper *line1) {
  if (lcd == nullptr) return;
  lcd->clear();
  lcd->setCursor(0, 0);
  lcd->print(line0);
  lcd->setCursor(0, 1);
  lcd->print(line1);
}

void lcdShow(const __FlashStringHelper *line0, const char *line1) {
  if (lcd == nullptr) return;
  lcd->clear();
  lcd->setCursor(0, 0);
  lcd->print(line0);
  lcd->setCursor(0, 1);
  lcd->print(line1);
}

void lcdShow(const char *line0, const char *line1) {
  if (lcd == nullptr) return;
  lcd->clear();
  lcd->setCursor(0, 0);
  lcd->print(line0);
  lcd->setCursor(0, 1);
  lcd->print(line1);
}

uint8_t scanI2CAddress() {
  for (byte addr = 1; addr < 127; addr++) {
    Wire.beginTransmission(addr);
    if (Wire.endTransmission() == 0) {
      if (addr == 0x27 || addr == 0x3F) return addr;
    }
  }
  return 0x27;
}

// ---------------- Button Helpers ----------------
// Bitmask: 0x01 = A (D8), 0x02 = B (D9), 0x04 = C (D10)
byte readButtonsRaw() {
  byte state = 0;
  if (digitalRead(BTN_A_PIN) == LOW) state |= 0x01;
  if (digitalRead(BTN_B_PIN) == LOW) state |= 0x02;
  if (digitalRead(BTN_C_PIN) == LOW) state |= 0x04;
  return state;
}

byte getStableButtons() {
  byte first = readButtonsRaw();
  if (first == 0) return 0;
  delay(35);
  byte second = readButtonsRaw();
  return (first == second) ? first : 0;
}

void waitButtonsReleased() {
  unsigned long start = millis();
  while (readButtonsRaw() != 0) {
    if (millis() - start > 3000UL) break;
    delay(20);
  }
  delay(40);
}

// ---------------- EEPROM Helpers ----------------
void resetVotesEEPROM() {
  votesA = 0;
  votesB = 0;
  votesC = 0;
  EEPROM.put(ADDR_MAGIC, (uint16_t)EEPROM_MAGIC);
  EEPROM.put(ADDR_VOTES_A, votesA);
  EEPROM.put(ADDR_VOTES_B, votesB);
  EEPROM.put(ADDR_VOTES_C, votesC);
  for (uint16_t i = 0; i < 128; i++) {
    setBit(hasVotedBits, i, false);
    EEPROM.update(ADDR_VOTED_BASE + i, 0);
  }
}

void resetEnrolledEEPROM() {
  for (uint16_t i = 0; i < 128; i++) {
    setBit(enrolledBits, i, false);
    EEPROM.update(ADDR_ENROLLED_BASE + i, 0);
  }
}

void loadEEPROM() {
  uint16_t magic = 0;
  EEPROM.get(ADDR_MAGIC, magic);
  if (magic != EEPROM_MAGIC) {
    Serial.println(F("[EEPROM] Initializing clean memory layout..."));
    resetVotesEEPROM();
    resetEnrolledEEPROM();
    return;
  }

  EEPROM.get(ADDR_VOTES_A, votesA);
  EEPROM.get(ADDR_VOTES_B, votesB);
  EEPROM.get(ADDR_VOTES_C, votesC);
  for (uint16_t i = 0; i < 128; i++) {
    setBit(hasVotedBits, i, EEPROM.read(ADDR_VOTED_BASE + i) == 1);
    setBit(enrolledBits, i, EEPROM.read(ADDR_ENROLLED_BASE + i) == 1);
  }
}

// ---------------- Fingerprint Helpers ----------------
void waitFingerRemoval(bool showPrompt = true) {
  if (showPrompt) {
    lcdShow(F("Remove Finger"), F("Please wait..."));
  }
  uint8_t clearCount = 0;
  unsigned long start = millis();
  while (clearCount < 2 && (millis() - start < 4000UL)) {
    uint8_t p = finger.getImage();
    if (p == FINGERPRINT_NOFINGER) {
      clearCount++;
    } else if (p == FINGERPRINT_OK) {
      clearCount = 0;
    }
    delay(80);
  }
  delay(200);
}

bool confirmFingerPresent() {
  if (finger.getImage() != FINGERPRINT_OK) return false;
  delay(90);
  if (finger.getImage() != FINGERPRINT_OK) return false;
  return true;
}

int scanFingerprintVerbose() {
  if (!confirmFingerPresent()) {
    return -2;
  }

  lcdShow(F("Finger Detected"), F("Scanning..."));
  Serial.println(F("[FP] Finger detected -> converting image..."));
  delay(60);

  uint8_t p = finger.image2Tz();
  if (p == FINGERPRINT_PACKETRECIEVEERR) {
    delay(80);
    p = finger.image2Tz();
  }
  if (p != FINGERPRINT_OK) {
    Serial.print(F("[FP] image2Tz failed, code: 0x"));
    Serial.println(p, HEX);
    return -3;
  }

  delay(60);
  p = finger.fingerSearch();
  if (p == FINGERPRINT_PACKETRECIEVEERR) {
    delay(80);
    p = finger.fingerSearch();
  }

  if (p == FINGERPRINT_OK) {
    Serial.print(F("[FP] Match! ID #"));
    Serial.print(finger.fingerID);
    Serial.print(F(" (conf="));
    Serial.print(finger.confidence);
    Serial.println(F(")"));
    return finger.fingerID;
  }
  if (p == FINGERPRINT_NOTFOUND) {
    Serial.println(F("[FP] Scanned OK, but not in database."));
    return -1;
  }

  Serial.print(F("[FP] Search error, code: 0x"));
  Serial.println(p, HEX);
  return -3;
}

// Prompts for Admin #1 fingerprint; returns true only if Admin verifies
bool verifyAdminFingerprint(unsigned long timeoutMs) {
  lcdShow(F("Admin Required"), F("Scan #1  C:Cncl"));
  Serial.println(F("[ADMIN] Waiting for Admin #1 verification..."));
  waitButtonsReleased();

  unsigned long start = millis();
  while (millis() - start < timeoutMs) {
    checkSerialCommands();
    if (currentMode != MODE_POLL_ENDED) {
      return false; // Interrupted by WIPEALL
    }

    if (getStableButtons() == 0x04) {
      waitButtonsReleased();
      finger.LEDcontrol(false);
      Serial.println(F("[ADMIN] Verification cancelled by Button C."));
      return false;
    }

    int id = scanFingerprintVerbose();
    if (id == -2) {
      delay(40);
      continue;
    }

    if (id == ADMIN_ID) {
      Serial.println(F("[ADMIN] Admin #1 verified for vote reset."));
      finger.LEDcontrol(false);
      return true;
    }

    if (id == -3) {
      lcdShow(F("Scan Unclear!"), F("Press Flat Again"));
      beepError();
      waitFingerRemoval(false);
      lcdShow(F("Admin Required"), F("Scan #1  C:Cncl"));
      start = millis(); // Give fresh window after unclear read
      continue;
    }

    // Any non-admin or unregistered finger is rejected
    lcdShow(F("Not Admin!"), F("Access Denied"));
    Serial.println(F("[ADMIN] Non-admin finger rejected."));
    beepError();
    delay(900);
    waitFingerRemoval(true);
    finger.LEDcontrol(false);
    return false;
  }

  lcdShow(F("Verify Timeout"), F("Reset Cancelled"));
  Serial.println(F("[ADMIN] Verification timed out."));
  beepError();
  delay(900);
  finger.LEDcontrol(false);
  return false;
}

uint16_t findNextFreeVoterID() {
  for (uint16_t id = MIN_VOTER_ID; id <= MAX_VOTER_ID; id++) {
    if (!getBit(enrolledBits, id)) {
      return id;
    }
  }
  return 0;
}

// Returns: 1 = enrolled, 0 = cancelled by Button C, -1 = failed
int enrollFingerID(uint16_t id, bool allowButtonExit) {
  char line0[17];
  if (id == ADMIN_ID) {
    snprintf_P(line0, sizeof(line0), PSTR("Enroll ADMIN #1"));
  } else {
    snprintf_P(line0, sizeof(line0), PSTR("Enroll ID #%u"), id);
  }
  lcdShow(line0, allowButtonExit ? F("Place Fngr C:Out") : F("Place Finger..."));
  Serial.print(F("[ENROLL] Waiting for finger for ID #"));
  Serial.println(id);

  // Step 1: Wait for confirmed finger placement
  while (true) {
    if (allowButtonExit && getStableButtons() == 0x04) {
      Serial.println(F("[ENROLL] Cancelled by Button C."));
      waitButtonsReleased();
      return 0;
    }
    if (confirmFingerPresent()) break;
    delay(IDLE_POLL_MS);
  }

  lcdShow(F("Finger Detected"), F("Capturing #1..."));
  delay(60);
  if (finger.image2Tz(1) != FINGERPRINT_OK) {
    lcdShow(F("Scan #1 Unclear"), F("Lift & Try Again"));
    beepError();
    waitFingerRemoval(false);
    delay(800);
    return -1;
  }

  beep(1500, 100);
  lcdShow(F("Step 1 OK!"), F("Remove Finger..."));
  waitFingerRemoval(false);

  lcdShow(F("Wait..."), F("Prepare Finger"));
  delay(500);

  // Step 2: Second scan
  lcdShow(line0, allowButtonExit ? F("Same Fngr  C:Out") : F("Place Same Fngr"));
  while (true) {
    if (allowButtonExit && getStableButtons() == 0x04) {
      Serial.println(F("[ENROLL] Cancelled by Button C."));
      waitButtonsReleased();
      return 0;
    }
    if (confirmFingerPresent()) break;
    delay(IDLE_POLL_MS);
  }

  lcdShow(F("Finger Detected"), F("Capturing #2..."));
  delay(60);
  if (finger.image2Tz(2) != FINGERPRINT_OK) {
    lcdShow(F("Scan #2 Unclear"), F("Lift & Try Again"));
    beepError();
    waitFingerRemoval(false);
    delay(800);
    return -1;
  }

  lcdShow(F("Creating Model"), F("Please Wait..."));
  delay(60);
  if (finger.createModel() != FINGERPRINT_OK) {
    lcdShow(F("Prints Mismatch"), F("Try Again!"));
    beepError();
    waitFingerRemoval(true);
    delay(800);
    return -1;
  }

  if (finger.storeModel(id) != FINGERPRINT_OK) {
    lcdShow(F("Save Failed!"), F("Sensor Error"));
    beepError();
    waitFingerRemoval(true);
    delay(800);
    return -1;
  }

  if (id < 128) {
    setBit(hasVotedBits, id, false);
    EEPROM.update(ADDR_VOTED_BASE + id, 0);
    if (id >= MIN_VOTER_ID) {
      setBit(enrolledBits, id, true);
      EEPROM.update(ADDR_ENROLLED_BASE + id, 1);
    }
  }

  char okLine[17];
  snprintf_P(okLine, sizeof(okLine), PSTR("Saved ID #%u!"), id);
  lcdShow(okLine, F("Remove Finger..."));
  Serial.print(F("[ENROLL] Successfully stored ID #"));
  Serial.println(id);
  beepSuccess();
  waitFingerRemoval(false);
  delay(500);
  return 1;
}

void ensureAdminExists() {
  if (finger.loadModel(ADMIN_ID) == FINGERPRINT_OK) {
    return;
  }
  Serial.println(F("[SETUP] No Admin (ID #1) found. Starting Admin enrollment..."));
  lcdShow(F("No Admin Found!"), F("Enroll Admin #1"));
  beep(1400, 150);
  delay(1500);

  while (enrollFingerID(ADMIN_ID, false) != 1) {
    // Keep prompting until Admin ID #1 is enrolled
  }
}

void wipeEntireDatabase() {
  Serial.println(F("[WIPEALL] Erasing all fingerprints & votes..."));
  lcdShow(F("Wiping All Data"), F("Please Wait..."));
  beep(600, 300);

  finger.emptyDatabase();
  resetVotesEEPROM();
  resetEnrolledEEPROM();

  lcdShow(F("All Data Wiped!"), F("Setup Admin #1"));
  delay(1500);
  ensureAdminExists();
}

// Fixed buffer command parser — zero String heap usage
void checkSerialCommands() {
  static char cmdBuf[12];
  static uint8_t idx = 0;

  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\r' || c == '\n') {
      if (idx > 0) {
        cmdBuf[idx] = '\0';
        idx = 0;
        if (strcmp_P(cmdBuf, PSTR("WIPEALL")) == 0) {
          wipeEntireDatabase();
          enterVotingMode();
        }
      }
    } else if (c != ' ' && c != '\t' && idx < sizeof(cmdBuf) - 1) {
      if (c >= 'a' && c <= 'z') c -= 32;
      cmdBuf[idx++] = c;
    }
  }
}

// ---------------- Mode Entry Helpers ----------------
void enterVotingMode() {
  if (isPollingComplete()) {
    enterPollEndedMode();
    return;
  }
  currentMode = MODE_VOTING;
  votingIdleStart = millis();
  lcdShow(F("Voting Mode"), F("Place Finger..."));
  waitButtonsReleased(); // Prevents wake-button press from re-triggering sleep
}

void enterSleepMode() {
  currentMode = MODE_SLEEP;
  finger.LEDcontrol(false);  // Turn sensor LED off; no getImage() while sleeping
  lcdShow(F("Sensor Sleeping"), F("Press Btn->Vote"));
  Serial.println(F("[SLEEP] Sensor sleeping. Press any button to wake."));
  waitButtonsReleased();
}

void enterPollEndedMode() {
  currentMode = MODE_POLL_ENDED;
  finger.LEDcontrol(false);  // Stop sensor LED once polling is complete

  char line0[17], line1[17];
  formatResultsLines(line0, sizeof(line0), line1, sizeof(line1));
  Serial.print(F("[POLL] All "));
  Serial.print(countRegisteredVoters());
  Serial.print(F(" registered voters voted! "));
  Serial.print(line0);
  Serial.print(F(" | "));
  Serial.println(line1);

  lcdShow(F("Polling Ended!"), F("All Votes Cast!"));
  beep(1600, 100);
  beep(2000, 100);
  beep(2500, 160);
  delay(1400);
  waitButtonsReleased();
}

void enterAdminMenu() {
  currentMode = MODE_ADMIN_MENU;
  finger.LEDcontrol(false);
  lcdShow(F("A:Res B:Enr C:Rs"), F("Hold C to Exit"));
  waitButtonsReleased();
}

// ---------------- Mode Handlers ----------------
void runVotingMode() {
  // Manual sleep trigger: pressing any button on idle Voting screen sleeps sensor
  if (getStableButtons() != 0) {
    waitButtonsReleased();
    beep(1000, 70);
    Serial.println(F("[SLEEP] Button pressed in Voting Mode -> Sleep."));
    enterSleepMode();
    return;
  }

  // Auto-sleep trigger: 60 seconds idle on Voting screen
  if (millis() - votingIdleStart >= SLEEP_TIMEOUT_MS) {
    Serial.println(F("[SLEEP] Idle 60s -> Sleep."));
    enterSleepMode();
    return;
  }

  int id = scanFingerprintVerbose();
  if (id == -2) return;

  // Any finger interaction resets the idle timer
  votingIdleStart = millis();

  if (id == -3) {
    lcdShow(F("Scan Unclear!"), F("Press Flat Again"));
    beepError();
    waitFingerRemoval(true);
    votingIdleStart = millis();
    lcdShow(F("Voting Mode"), F("Place Finger..."));
    return;
  }

  if (id == -1) {
    lcdShow(F("Not Registered!"), F("Access Denied"));
    beepError();
    delay(800);
    waitFingerRemoval(true);
    votingIdleStart = millis();
    lcdShow(F("Voting Mode"), F("Place Finger..."));
    return;
  }

  if (id == ADMIN_ID) {
    Serial.println(F("[ADMIN] Admin authenticated."));
    lcdShow(F("Admin Verified!"), F("Opening Menu..."));
    beepSuccess();
    delay(400);
    enterAdminMenu();
    return;
  }

  if (id < MIN_VOTER_ID || id > MAX_VOTER_ID) {
    lcdShow(F("Invalid ID!"), F("Contact Admin"));
    beepError();
    waitFingerRemoval(true);
    votingIdleStart = millis();
    lcdShow(F("Voting Mode"), F("Place Finger..."));
    return;
  }

  if (getBit(hasVotedBits, id)) {
    char line1[17];
    snprintf_P(line1, sizeof(line1), PSTR("ID #%d Already"), id);
    lcdShow(F("Duplicate Vote!"), line1);
    Serial.print(F("[VOTE] Duplicate attempt by ID #"));
    Serial.println(id);
    beepError();
    delay(800);
    waitFingerRemoval(true);
    votingIdleStart = millis();
    lcdShow(F("Voting Mode"), F("Place Finger..."));
    return;
  }

  char idLine[17];
  snprintf_P(idLine, sizeof(idLine), PSTR("Matched ID #%d!"), id);
  lcdShow(idLine, F("Vote: A / B / C"));
  beep(1800, 120);
  waitButtonsReleased();

  unsigned long start = millis();
  bool voted = false;

  while (millis() - start < VOTE_TIMEOUT_MS && !voted) {
    byte btn = getStableButtons();

    if (btn == 0x01) {
      votesA++;
      EEPROM.put(ADDR_VOTES_A, votesA);
      voted = true;
      lcdShow(F("Voted: Cand A"), F("Saving Vote..."));
    } else if (btn == 0x02) {
      votesB++;
      EEPROM.put(ADDR_VOTES_B, votesB);
      voted = true;
      lcdShow(F("Voted: Cand B"), F("Saving Vote..."));
    } else if (btn == 0x04) {
      votesC++;
      EEPROM.put(ADDR_VOTES_C, votesC);
      voted = true;
      lcdShow(F("Voted: Cand C"), F("Saving Vote..."));
    } else if (btn != 0) {
      lcdShow(F("One Btn Only!"), F("Vote: A / B / C"));
      beepError();
      waitButtonsReleased();
    }
    delay(15);
  }

  if (voted) {
    setBit(hasVotedBits, id, true);
    EEPROM.update(ADDR_VOTED_BASE + id, 1);
    Serial.print(F("[VOTE] Recorded vote for ID #"));
    Serial.println(id);
    beepSuccess();
    delay(800);
    lcdShow(F("Vote Saved!"), F("Remove Finger..."));
    waitFingerRemoval(false);

    // End polling immediately if all registered voters have cast their vote
    if (isPollingComplete()) {
      enterPollEndedMode();
      return;
    }

    lcdShow(F("Ready for Next"), F("Please Wait..."));
    delay(600);
  } else {
    lcdShow(F("Time Out!"), F("Vote Cancelled"));
    Serial.println(F("[VOTE] Timed out."));
    beepError();
    delay(800);
    waitFingerRemoval(true);
  }

  votingIdleStart = millis();
  lcdShow(F("Voting Mode"), F("Place Finger..."));
  waitButtonsReleased();
}

void runSleepMode() {
  // Never calls finger.getImage() here — sensor LED remains completely off
  while (currentMode == MODE_SLEEP) {
    checkSerialCommands();
    if (getStableButtons() != 0) {
      waitButtonsReleased();
      beep(1600, 80);
      Serial.println(F("[SLEEP] Button pressed -> Waking up to Voting Mode."));
      enterVotingMode();
      return;
    }
    delay(25);
  }
}

void runPollEndedMode() {
  char line0[17], line1[17];
  formatResultsLines(line0, sizeof(line0), line1, sizeof(line1));

  bool showResetHint = false;
  unsigned long lastSwitch = millis();
  lcdShow(line0, line1);

  while (currentMode == MODE_POLL_ENDED) {
    checkSerialCommands();

    // Alternate every 3s between final results and reset option
    if (millis() - lastSwitch >= 3000UL) {
      lastSwitch = millis();
      showResetHint = !showResetHint;
      if (showResetHint) {
        lcdShow(F("Polling Ended!"), F("A:Reset Votes"));
      } else {
        lcdShow(line0, line1);
      }
    }

    byte btn = getStableButtons();
    if (btn == 0x01) {
      waitButtonsReleased();
      beep(1200, 90);
      lcdShow(F("Reset All Votes?"), F("A:Yes   C:Cancel"));

      // Confirmation prompt -> then Admin fingerprint verification
      while (currentMode == MODE_POLL_ENDED) {
        checkSerialCommands();
        byte cBtn = getStableButtons();
        if (cBtn == 0x01) {
          waitButtonsReleased();
          beep(1500, 80);

          if (verifyAdminFingerprint(VERIFY_TIMEOUT_MS)) {
            resetVotesEEPROM();
            Serial.println(F("[POLL] Admin verified. Votes reset."));
            lcdShow(F("Admin Verified!"), F("Votes Cleared!"));
            beepSuccess();
            delay(1500);
            enterVotingMode();
            return;
          } else {
            if (currentMode != MODE_POLL_ENDED) return;
            showResetHint = false;
            lastSwitch = millis();
            lcdShow(line0, line1);
            break;
          }
        } else if (cBtn == 0x04) {
          waitButtonsReleased();
          showResetHint = false;
          lastSwitch = millis();
          lcdShow(line0, line1);
          break;
        }
        delay(15);
      }
    }

    delay(20);
  }
}

void runAdminMenu() {
  unsigned long enteredAt = millis();

  while (currentMode == MODE_ADMIN_MENU) {
    checkSerialCommands();
    if (millis() - enteredAt > ADMIN_TIMEOUT_MS) {
      Serial.println(F("[ADMIN] Menu timeout -> Voting Mode"));
      enterVotingMode();
      return;
    }

    byte btn = getStableButtons();
    if (btn == 0x01) {
      Serial.println(F("[ADMIN] Button A -> Results"));
      waitButtonsReleased();
      currentMode = MODE_RESULTS;
      return;
    } else if (btn == 0x02) {
      Serial.println(F("[ADMIN] Button B -> Register"));
      waitButtonsReleased();
      currentMode = MODE_REGISTER;
      return;
    } else if (btn == 0x04) {
      unsigned long pressStart = millis();
      uint8_t releaseCount = 0;
      while (releaseCount < 2) {
        if (readButtonsRaw() == 0x04) {
          releaseCount = 0;
          if (millis() - pressStart >= HOLD_EXIT_MS) {
            Serial.println(F("[ADMIN] Hold C -> Exit to Voting Mode"));
            beep(1400, 120);
            waitButtonsReleased();
            enterVotingMode();
            return;
          }
        } else {
          releaseCount++;
        }
        delay(20);
      }
      Serial.println(F("[ADMIN] Tap C -> Reset Menu"));
      waitButtonsReleased();
      currentMode = MODE_RESET_MENU;
      return;
    }

    delay(15);
  }
}

void runResultsMode() {
  char line0[17], line1[17];
  formatResultsLines(line0, sizeof(line0), line1, sizeof(line1));
  lcdShow(line0, line1);

  Serial.print(F("[RESULTS] "));
  Serial.print(line0);
  Serial.print(F(" | "));
  Serial.println(line1);

  waitButtonsReleased();

  while (currentMode == MODE_RESULTS) {
    checkSerialCommands();
    if (getStableButtons() != 0) {
      waitButtonsReleased();
      enterAdminMenu();
      return;
    }
    delay(15);
  }
}

void runRegisterMode() {
  lcdShow(F("Register Mode"), F("Preparing..."));
  waitButtonsReleased();

  while (currentMode == MODE_REGISTER) {
    uint16_t nextID = findNextFreeVoterID();
    if (nextID == 0) {
      lcdShow(F("Memory Full!"), F("Max 127 IDs"));
      beepError();
      delay(2000);
      enterAdminMenu();
      return;
    }

    int res = enrollFingerID(nextID, true);
    if (res == 0) {
      enterAdminMenu();
      return;
    }
  }
}

void runResetMenu() {
  lcdShow(F("A:Votes B:Vt+FP"), F("C:Cancel"));
  beep(1200, 100);
  waitButtonsReleased();

  while (currentMode == MODE_RESET_MENU) {
    checkSerialCommands();
    byte btn = getStableButtons();

    if (btn == 0x01) {
      waitButtonsReleased();
      resetVotesEEPROM();
      lcdShow(F("Votes Cleared!"), F("Fingerprints OK"));
      Serial.println(F("[RESET] Votes cleared. Fingerprints preserved."));
      beepSuccess();
      delay(1500);
      enterAdminMenu();
      return;
    } else if (btn == 0x02) {
      waitButtonsReleased();
      lcdShow(F("Clearing Voters"), F("Keep Admin #1..."));
      Serial.println(F("[RESET] Clearing votes and voter fingerprints (ID 2..127)..."));

      for (uint16_t id = MIN_VOTER_ID; id <= MAX_VOTER_ID; id++) {
        finger.deleteModel(id);
        delay(10);
        if (id % 25 == 0) {
          char prog[17];
          snprintf_P(prog, sizeof(prog), PSTR("Cleared %u/127"), id);
          lcdShow(F("Clearing Voters"), prog);
        }
      }
      resetVotesEEPROM();
      resetEnrolledEEPROM();

      lcdShow(F("Voters Cleared!"), F("Admin #1 Kept"));
      Serial.println(F("[RESET] Done. Admin ID #1 preserved."));
      beepSuccess();
      delay(1500);
      enterAdminMenu();
      return;
    } else if (btn == 0x04) {
      waitButtonsReleased();
      enterAdminMenu();
      return;
    }
    delay(15);
  }
}

// ---------------- Setup & Main Loop ----------------
void setup() {
  Serial.begin(9600);
  Serial.println(F("=== Biometric Voting System Booting ==="));

  pinMode(BTN_A_PIN, INPUT_PULLUP);
  pinMode(BTN_B_PIN, INPUT_PULLUP);
  pinMode(BTN_C_PIN, INPUT_PULLUP);
  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);

  Wire.begin();
  uint8_t lcdAddr = scanI2CAddress();
  Serial.print(F("[BOOT] LCD I2C Addr: 0x"));
  Serial.println(lcdAddr, HEX);

  lcd = new LiquidCrystal_I2C(lcdAddr, 16, 2);
  lcd->init();
  lcd->backlight();
  lcdShow(F("Voting System"), F("Initializing..."));

  finger.begin(57600);
  delay(1000);

  bool sensorOK = false;
  for (uint8_t attempt = 0; attempt < 5; attempt++) {
    if (finger.verifyPassword()) {
      sensorOK = true;
      break;
    }
    delay(300);
  }
  if (!sensorOK) {
    lcdShow(F("Sensor Error!"), F("Check D2/D3/5V"));
    Serial.println(F("[ERROR] R307S not found!"));
    beepError();
    while (1) { delay(100); }
  }

  loadEEPROM();
  finger.getTemplateCount();
  Serial.print(F("[BOOT] Sensor OK. Templates stored: "));
  Serial.println(finger.templateCount);
  Serial.print(F("[BOOT] Registered voters (excl. Admin): "));
  Serial.println(countRegisteredVoters());
  Serial.println(F("[TIP] Send WIPEALL in Serial Monitor to clear all old fingerprints."));

  ensureAdminExists();

  beepSuccess();
  enterVotingMode();
}

void loop() {
  checkSerialCommands();

  switch (currentMode) {
    case MODE_VOTING:     runVotingMode();    break;
    case MODE_SLEEP:      runSleepMode();     break;
    case MODE_POLL_ENDED: runPollEndedMode(); break;
    case MODE_ADMIN_MENU: runAdminMenu();     break;
    case MODE_RESULTS:    runResultsMode();   break;
    case MODE_REGISTER:   runRegisterMode();  break;
    case MODE_RESET_MENU: runResetMenu();     break;
  }
  delay(50);
}