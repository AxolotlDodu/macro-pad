#include <HID-Project.h>
#include <HID-Settings.h>
#include <EEPROM.h>

// --------------- Part to adapt ---------------

#define BUTTON_PIN1  2
#define BUTTON_PIN2  3
#define BUTTON_PIN3  4
#define BUTTON_PIN4  5
#define BUTTON_PIN5  6
#define BUTTON_PIN6  7
#define BUTTON_PIN7  8
#define BUTTON_PIN8  9
#define BUTTON_PIN9  10
#define BUTTON_PIN10 14
#define BUTTON_PIN11 15
#define BUTTON_PIN12 16

// --------------- ^^^ Part to adapt ^^^ ---------------

class Button {
  public:
  const uint8_t pin;
  const uint8_t bitIndex;

  Button(uint8_t p, uint8_t idx) : pin(p), bitIndex(idx) {}

  boolean update(){
    boolean state = !digitalRead(pin);
    if(state == pressed || (millis() - lastPressed <= debounceTime)){
      return pressed;
    }
    lastPressed = millis();
    pressed = state;
    return pressed;
  }

  private:
  const unsigned long debounceTime = 30;
  unsigned long lastPressed = 0;
  boolean pressed = 0;
};

Button buttons[] = {
  {BUTTON_PIN1, 0}, {BUTTON_PIN2, 1}, {BUTTON_PIN3, 2}, {BUTTON_PIN4, 3},
  {BUTTON_PIN5, 4}, {BUTTON_PIN6, 5}, {BUTTON_PIN7, 6}, {BUTTON_PIN8, 7},
  {BUTTON_PIN9, 8}, {BUTTON_PIN10, 9}, {BUTTON_PIN11, 10}, {BUTTON_PIN12, 11},
};
const uint8_t NumButtons = sizeof(buttons) / sizeof(Button);

// --------------- Mode clavier (pavé numérique) ---------------
// Chaque touche peut porter une action clavier, enregistrée dans l'EEPROM du pad.
// Le pad l'envoie lui-même comme un vrai clavier USB : aucune app n'est nécessaire,
// sauf pour programmer les touches (web-app).

enum KeyType : uint8_t { KEY_TYPE_NONE = 0, KEY_TYPE_KEYBOARD = 1, KEY_TYPE_CONSUMER = 2 };

struct KeyAction {
  uint8_t type;
  uint8_t modifiers; // bit 0 = Ctrl, 1 = Maj, 2 = Alt, 3 = Meta (gauche)
  uint16_t code;     // code HID clavier ou multimédia
};

const uint8_t EEPROM_MAGIC = 0xB1; // à changer si la structure KeyAction change
const int EEPROM_ADDR_MAGIC = 0;
const int EEPROM_ADDR_KEYMAP = 1;

// Host -> pad : [commande, nombre de touches, KeyAction x 12]
const uint8_t CMD_SET_KEYMAP = 0x10;
const uint8_t CMD_GET_KEYMAP = 0x11;
// Pad -> host : les 4 premiers octets restent ceux d'un rapport normal,
// puis [REPLY_KEYMAP, nombre de touches, KeyAction x 12].
const uint8_t REPLY_KEYMAP = 0xA5;

KeyAction keymap[NumButtons];

static_assert(sizeof(KeyAction) == 4, "KeyAction doit faire 4 octets");
static_assert(6 + sizeof(keymap) <= 64, "La reponse doit tenir dans un rapport");

uint8_t rawhidBuffer[64];
uint8_t lastReport[4] = {0, 0, 0, 0};
uint16_t lastMask = 0;
bool rawPending = false; // un rapport brut attend d'être envoyé

// Donne accès au numéro d'endpoint de RawHID, protégé dans la bibliothèque.
struct RawHIDAccess : RawHID_ {
  static uint8_t endpoint(){ return RawHID.*(&RawHIDAccess::pluggedEndpoint); }
};

// Quand aucune app ne lit le pad, le tampon USB reste plein et RawHID.write() bloque
// jusqu'à 250 ms à chaque appui. On n'écrit donc que s'il y a de la place.
void sendPendingRaw(){
  if(!rawPending || USB_SendSpace(RawHIDAccess::endpoint()) < 64) return;
  uint8_t fullReport[64] = {0};
  memcpy(fullReport, lastReport, sizeof(lastReport));
  RawHID.write(fullReport, sizeof(fullReport));
  rawPending = false;
}

void loadKeymap(){
  if(EEPROM.read(EEPROM_ADDR_MAGIC) == EEPROM_MAGIC){
    EEPROM.get(EEPROM_ADDR_KEYMAP, keymap);
  }
  // Sinon : première utilisation, toutes les touches restent sans action clavier.
}

void applyKeys(uint16_t mask){
  // Clavier : on reconstruit le rapport à partir des touches enfoncées, ce qui gère
  // l'appui long et deux touches qui partagent le même modificateur.
  Keyboard.removeAll();
  for(uint8_t i = 0; i < NumButtons; i++){
    if(!(mask & (1 << i)) || keymap[i].type != KEY_TYPE_KEYBOARD) continue;
    for(uint8_t m = 0; m < 4; m++){
      if(keymap[i].modifiers & (1 << m)) Keyboard.add(KeyboardKeycode(KEY_LEFT_CTRL + m));
    }
    if(keymap[i].code) Keyboard.add(KeyboardKeycode(keymap[i].code));
  }
  Keyboard.send();

  // Multimédia : uniquement les touches qui viennent de changer.
  uint16_t changed = mask ^ lastMask;
  for(uint8_t i = 0; i < NumButtons; i++){
    if(!(changed & (1 << i)) || keymap[i].type != KEY_TYPE_CONSUMER) continue;
    if(mask & (1 << i)) Consumer.press(ConsumerKeycode(keymap[i].code));
    else Consumer.release(ConsumerKeycode(keymap[i].code));
  }
}

void sendKeymap(){
  uint8_t reply[64] = {0};
  memcpy(reply, lastReport, sizeof(lastReport));
  reply[4] = REPLY_KEYMAP;
  reply[5] = NumButtons;
  memcpy(&reply[6], keymap, sizeof(keymap));
  RawHID.write(reply, sizeof(reply));
}

void handleOutputReport(uint8_t* data, uint8_t len){
  if(len < 1) return;

  if(data[0] == CMD_SET_KEYMAP && len >= 2 + sizeof(keymap) && data[1] == NumButtons){
    Keyboard.releaseAll(); // une touche enfoncée pendant la programmation ne doit pas rester bloquée
    Consumer.releaseAll();
    memcpy(keymap, &data[2], sizeof(keymap));
    EEPROM.put(EEPROM_ADDR_KEYMAP, keymap); // n'écrit que les octets modifiés
    EEPROM.update(EEPROM_ADDR_MAGIC, EEPROM_MAGIC);
    sendKeymap();
  } else if(data[0] == CMD_GET_KEYMAP){
    sendKeymap();
  }
  // Les autres commandes (page/heure/notif) concernent l'écran : rien à en faire ici.
}

void setup() {
  Serial.begin(9600);

  for(int i = 0; i < NumButtons; i++){
    pinMode(buttons[i].pin, INPUT_PULLUP);
  }

  loadKeymap();
  Keyboard.begin();
  Consumer.begin();
  RawHID.begin(rawhidBuffer, sizeof(rawhidBuffer));
}

void loop() {
  uint16_t buttonMask = 0;

  for(int i = 0; i < NumButtons; i++){
    if(buttons[i].update()){
      buttonMask |= (1 << buttons[i].bitIndex);
    }
  }

  if(buttonMask != lastMask){
    applyKeys(buttonMask);
    lastMask = buttonMask;

    // Rapport brut pour l'app Windows et la web-app.
    lastReport[0] = (uint8_t)(buttonMask & 0xFF);
    lastReport[1] = (uint8_t)((buttonMask >> 8) & 0x0F);
    rawPending = true;
  }
  sendPendingRaw();

  if(RawHID.available()){
    uint8_t buffer[64];
    int count = RawHID.readBytes((char*)buffer, sizeof(buffer));
    if(count > 0) handleOutputReport(buffer, (uint8_t)count);
  }
}