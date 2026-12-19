#include <Arduino.h>

// === HIER EINTRAGEN: WLAN UND RASPBERRY PI ==========================
const char *WLAN_NAME     = "***********";  // Name deines WLANs
const char *WLAN_PASSWORT = "**********";  // Passwort deines WLANs
const char *PI_URL = "http://192.***.*.**:8080";  // Alternativ: IP des Pi
// ==================================================================

#include <WiFi.h>
#include <Wire.h>
#include <HTTPClient.h>
#include <esp_camera.h>
#include <img_converters.h>
#include <esp_system.h>
#include <SD_MMC.h>
// Pins laut Steckplan: Feuchtesensoren bleiben an 3V3, nicht an GPIO14.
constexpr int SOIL1 = 1;
constexpr int SOIL2 = 2;
constexpr uint32_t SOIL_INTERVAL_MS = 30UL * 60 * 1000;
constexpr int LIGHT_PINS[]={47,41};
uint32_t soilAt, bootId;
uint32_t photoAt;
bool photoTaken;
bool requireClosed;
bool ready;

bool sdReady;

void light(bool on)  {
  for(int pin: LIGHT_PINS) digitalWrite(pin,on ? HIGH : LOW);
}

// --- SD-Backup und Upload an den Pi ---
void backup(const char* id,const char* suffix,const uint8_t* data,size_t n)  {
  if(!sdReady) return;
  File file=SD_MMC.open((String("/")+id+suffix).c_str(),FILE_WRITE);
  if(!file || file.write(data,n)!=n) Serial.println("SD: Speicherung fehlgeschlagen");
  if(file) file.close();
}

bool transmit(const char* route,const char* type,uint8_t* data,size_t n,const char* id) {
  if(WiFi.status()!=WL_CONNECTED) {
    Serial.println("WLAN offline; Upload wartet auf Verbindung");
    return false;
  }
  for(int attempt=0;attempt<2;attempt++) {
    WiFiClient client;
    HTTPClient h;
    h.setConnectTimeout(2000);
    h.setTimeout(3000);
    if(!h.begin(client,String(PI_URL)+route)) {
      Serial.printf("Upload %s: Serveradresse ungueltig\n",route);
      return false;
    }
    h.addHeader("Content-Type",type);
    h.addHeader("X-Sample-ID",id);
    int code=h.POST(data,n);
    Serial.printf("Upload %s [%s]: %s (HTTP %d)\n",route,id,code>=200 && code<300 ? "OK" : "fehlgeschlagen",code);
    h.end();
    if(code>=200 && code<300)return true;
    if(attempt==0)delay(500);
  }
  return false;
}

struct UploadKind { const char* suffix; const char* route; const char* mime; };
const UploadKind uploadKinds[] = {
  {"-soil.json", "/soil", "application/json"},
  {"-camera.json", "/camera", "application/json"},
  {".jpg", "/image", "image/jpeg"},
  {"-log.txt", "/log", "text/plain"}
};

void markSent(const String& path) {
  File f = SD_MMC.open(path + ".sent", FILE_WRITE);
  if (f) f.close();
}

void post(const char* route,const char* type,uint8_t* data,size_t n,const char* id) {
  if (!transmit(route,type,data,n,id) || !sdReady) return;
  for (const auto& kind : uploadKinds)
    if (strcmp(route,kind.route)==0) markSent(String("/")+id+kind.suffix);
}

void retryUploads() {
  if (!sdReady || WiFi.status()!=WL_CONNECTED) return;
  File dir = SD_MMC.open("/");
  if (!dir) return;
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
    if (f.isDirectory()) continue;
    String path = f.path();
    for (const auto& kind : uploadKinds) {
      if (!path.endsWith(kind.suffix) || SD_MMC.exists(path+".sent")) continue;
      String id = path.substring(1,path.length()-strlen(kind.suffix));
      if (id.length()<10 || id.length()>19 || id[8]!='-' ||
          strspn(id.substring(0,8).c_str(),"0123456789abcdef")!=8 ||
          strspn(id.c_str()+9,"0123456789")!=id.length()-9) continue;
      size_t n = f.size();
      if (!n || n>300000) continue;
      auto* bytes = static_cast<uint8_t*>(ps_malloc(n));
      if (!bytes) return;
      bool complete = f.read(bytes,n)==n;
      f.close();
      if (complete && transmit(kind.route,kind.mime,bytes,n,id.c_str())) markSent(path);
      free(bytes);
      return;
    }
  }
}

void idFor(char* id) {
  snprintf(id,40,"%08lx-%lu",(unsigned long)bootId,(unsigned long)millis());
}

void logEvent(const String& text) {
  char id[40];
  idFor(id);
  Serial.println(text);
  auto data=(uint8_t*)text.c_str();
  backup(id,"-log.txt",data,text.length());
  post("/log","text/plain",data,text.length(),id);
}

// --- Bodenfeuchte ---
void soil() {
  char id[40],msg[160];
  idFor(id);
  unsigned a=0,b=0;
  for(int j=0;j<32;j++) {
    a+=analogReadMilliVolts(SOIL1);
    b+=analogReadMilliVolts(SOIL2);
    delay(2);
  }
  snprintf(msg,sizeof msg,"{\"soil1_mv\":%u,\"soil2_mv\":%u}",a/32,b/32);
  Serial.println(msg);
  backup(id,"-soil.json",(uint8_t*)msg,strlen(msg));
  post("/soil","application/json",(uint8_t*)msg,strlen(msg),id);
}

// --- Foto und Farbauswertung ---
constexpr uint32_t KLAPPE_WARTEN_MS = 30000;
constexpr uint32_t LICHT_WARTEN_MS = 1000;
enum class FotoPhase { Offen, VorFoto, LichtAn, NachFoto };
FotoPhase fotoPhase = FotoPhase::Offen;
uint32_t phaseSeit;

// Das Bild bleibt bis zum Öffnen im RAM. Kein WLAN-Upload hält die Klappe zu.
struct Aufnahme {
  char id[40], msg[300];
  uint8_t* jpg;
  size_t len;
  bool valid, encoded;
} aufnahme{};

void measure() {
  auto& id = aufnahme.id;
  auto& msg = aufnahme.msg;
  auto& jpg = aufnahme.jpg;
  auto& len = aufnahme.len;
  auto& valid = aufnahme.valid;
  auto& encoded = aufnahme.encoded;
  idFor(id);
  for(int i=0;i<6;i++) {
    auto f=esp_camera_fb_get();
    if(f)esp_camera_fb_return(f);
  }
  char lux[24] = "null";
  auto f=esp_camera_fb_get();
  light(false);
  phaseSeit = millis();
  valid=f && f->format==PIXFORMAT_RGB565 && f->len>=f->width*f->height*2;
  if(valid) {
    unsigned sr=0,sg=0,sb=0,bright=0,green=0,hues=0;
    int32_t exg=0;
    double x=0,y=0;
    unsigned n=f->width*f->height;
    for(unsigned i=0;i<n;i++) {
      unsigned v=(f->buf[2*i]<<8)|f->buf[2*i+1];
      int r=(v>>11)*255/31,g=((v>>5)&63)*255/63,b=(v&31)*255/31;
      sr+=r;
      sg+=g;
      sb+=b;
      if(54*r+183*g+19*b<40*256)continue;
      bright++;
      exg+=2*g-r-b;
      if(g>=r+12 && g>=b+12)green++;
      int hi=max(r,max(g,b)),lo=min(r,min(g,b)),d=hi-lo;
      if(d<12)continue;
      double h=(hi==r?(g-b)/(double)d:hi==g?2+(b-r)/(double)d:4+(r-g)/(double)d)*PI/3;
      x+=cos(h);
      y+=sin(h);
      hues++;
    }
    char h[32]="null",gp[32]="null",e[32]="null";
    if(hues && hypot(x,y)/hues>0.05)snprintf(h,sizeof h,"%.2f",fmod(atan2(y,x)*180/PI+360,360));
    if(bright) {
      snprintf(gp,sizeof gp,"%.2f",100.0*green/bright);
      snprintf(e,sizeof e,"%.2f",(double)exg/bright);
    }
    encoded=frame2jpg(f,80,&jpg,&len);
    snprintf(msg,sizeof msg,"{\"r\":%.2f,\"g\":%.2f,\"b\":%.2f,\"green_pct\":%s,\"exg\":%s,\"hue_deg\":%s,\"bright_pixels\":%u,\"pixels\":%u,\"jpeg\":%s,\"box_lux\":%s}",(double)sr/n,(double)sg/n,(double)sb/n,gp,e,h,bright,n,encoded?"true":"false",lux);
  }
  if(f)esp_camera_fb_return(f);
}

void sendPhoto() {
  const auto& id = aufnahme.id;
  auto& msg = aufnahme.msg;
  auto* jpg = aufnahme.jpg;
  const size_t len = aufnahme.len;
  const bool encoded = aufnahme.encoded;
  if(aufnahme.valid) {
    backup(id,"-camera.json",(uint8_t*)msg,strlen(msg));
    if(encoded)backup(id,".jpg",jpg,len);
    Serial.println(msg);
    post("/camera","application/json",(uint8_t*)msg,strlen(msg),id);
    if(encoded)post("/image","image/jpeg",jpg,len,id);
  }
  else logEvent("Kamera: kein gueltiges RGB565-Bild");
  free(jpg);
  aufnahme = Aufnahme{};
}

// --- Start: Klappe, Kamera, SD und WLAN ---
constexpr int MOTOR_A=14, MOTOR_B=21, MOTOR_EN=42;
constexpr uint8_t LIMIT_ADDR=0x20;
constexpr uint32_t DRIVE_LIMIT_MS=1500;
bool limitsReady;
int limits() {
  if(!limitsReady || Wire.requestFrom(LIMIT_ADDR, uint8_t(1)) != 1) return -1;
  int bits=Wire.read();
  int open=bits&3, closed=(bits>>2)&3;
  if((open!=1 && open!=2) || (closed!=1 && closed!=2) || (open==1 && closed==1)) return -1;
  return (open==1 ? 1 : 0) | (closed==1 ? 2 : 0);
}
void motorOff() {
  digitalWrite(MOTOR_EN,LOW);
  digitalWrite(MOTOR_A,LOW);
  digitalWrite(MOTOR_B,LOW);
}
bool moveLid(bool open) {
  const int target=open ? 1 : 2;
  const int state=limits();
  if(state<0) return false;
  if(state&target) return true;
  // IN1/GPIO14 closes, IN2/GPIO21 opens.
  digitalWrite(MOTOR_A,!open);
  digitalWrite(MOTOR_B,open);
  const uint32_t start=millis();
  digitalWrite(MOTOR_EN,HIGH);
  while(millis()-start<DRIVE_LIMIT_MS) {
    const int pos=limits();
    if(pos<0 || (pos&target)) {
      motorOff();
      return pos>=0;
    }
    delay(2);
  }
  motorOff();
  return false;
}
bool motorCycle, motorFault;
void failLid() {
  motorOff();
  light(false);
  motorFault=true;
  motorCycle=false;
  fotoPhase=FotoPhase::Offen;
  Serial.println("Klappenfehler: Endschalter/Bus oder Fahrzeit. Motor gesperrt bis Neustart.");
}

constexpr uint8_t BOARD_RGB_PIN = 48;

void disableBoardRgb() {
  for (int attempt = 0; attempt < 3; ++attempt) {
    neopixelWrite(BOARD_RGB_PIN, 0, 0, 0);
    delay(2);  // Let the pixel latch the all-off frame.
  }
}

void setup() {
  const uint32_t bootStarted = millis();
  pinMode(MOTOR_EN, OUTPUT);
  digitalWrite(MOTOR_EN, LOW);
  pinMode(MOTOR_A, OUTPUT);
  pinMode(MOTOR_B, OUTPUT);
  motorOff();
  Serial.begin(115200);
  bootId=esp_random();
  for(int pin: LIGHT_PINS)pinMode(pin,OUTPUT);
  light(false);
  delay(50);
  disableBoardRgb();
  camera_config_t c{};
  c.ledc_channel=LEDC_CHANNEL_0;
  c.ledc_timer=LEDC_TIMER_0;
  c.pin_d0=11;
  c.pin_d1=9;
  c.pin_d2=8;
  c.pin_d3=10;
  c.pin_d4=12;
  c.pin_d5=18;
  c.pin_d6=17;
  c.pin_d7=16;
  c.pin_xclk=15;
  c.pin_pclk=13;
  c.pin_vsync=6;
  c.pin_href=7;
  // GPIO4/5 remain dedicated to the onboard camera control bus.
  const bool busReady=Wire.begin(4,5,100000);
  Wire.setTimeOut(20);
  if(busReady) {
    Wire.beginTransmission(LIMIT_ADDR);
    Wire.write(0xff);
    limitsReady=Wire.endTransmission()==0;
  }
  c.pin_sccb_sda = -1; // Use the I2C controller already initialized by Wire.
  c.pin_sccb_scl = -1;
  c.sccb_i2c_port = 0;
  c.pin_pwdn=-1;
  c.pin_reset=-1;
  c.xclk_freq_hz=10000000;
  c.pixel_format=PIXFORMAT_RGB565;
  c.frame_size=FRAMESIZE_QVGA;
  c.fb_count=1;
  c.fb_location=CAMERA_FB_IN_PSRAM;
  c.grab_mode=CAMERA_GRAB_WHEN_EMPTY;
  auto err=busReady ? esp_camera_init(&c) : ESP_FAIL;
  ready=err==ESP_OK;
  Serial.printf("Kamera init: 0x%x, PSRAM: %u\n",err,(unsigned)ESP.getPsramSize());
  if(ready) {
    sensor_t* sensor=esp_camera_sensor_get();
    if(sensor && sensor->set_whitebal && sensor->set_whitebal(sensor,0)!=0)
    Serial.println("Kamera: Weissabgleich konnte nicht deaktiviert werden");
  }
  sdReady=SD_MMC.setPins(39,38,40) && SD_MMC.begin("/sdcard",true);
  Serial.println(sdReady ? "SD bereit" : "SD nicht verfuegbar");
  WiFi.onEvent([](WiFiEvent_t, WiFiEventInfo_t info) {
    Serial.printf("WLAN getrennt (Grund %u)\n", unsigned(info.wifi_sta_disconnected.reason));
  }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  if(*WLAN_NAME) {
    WiFi.begin(WLAN_NAME,WLAN_PASSWORT);
    uint32_t started=millis();
    while(WiFi.status()!=WL_CONNECTED && millis()-started<10000UL) delay(100);
    if(WiFi.status()==WL_CONNECTED) Serial.printf("WLAN verbunden: %s\n",WiFi.localIP().toString().c_str());
    else Serial.println("WLAN noch offline; Messung startet trotzdem.");
  }
  else Serial.println("WLAN: WLAN_NAME und WLAN_PASSWORT oben in src/main.cpp eintragen.");
  logEvent(String("Start: Reset-Code ")+(int)esp_reset_reason()+ (ready ? " / Kamera bereit" : " / Kamera-Init fehlgeschlagen"));
  // One startup photo with the test lights; never moves the lid.
  // Count initialization time toward the 15-second startup wait.
  const uint32_t bootElapsed = millis() - bootStarted;
  if (bootElapsed < 15000UL) delay(15000UL - bootElapsed);
  Serial.println("Starttest: Messlicht an, automatisches Foto ohne Motor.");
  const uint32_t lightStarted=millis();
  light(true);
  if (ready) {
    delay(LICHT_WARTEN_MS);
    measure();
  } else {
    Serial.println("Startfoto nicht moeglich: Kamera nicht bereit.");
  }
  const uint32_t lightElapsed=millis()-lightStarted;
  if (lightElapsed<10000UL) delay(10000UL-lightElapsed);
  light(false);
  if (ready) {
    photoTaken=true;
    photoAt=millis();
    sendPhoto();
  }
  soilAt=millis()-SOIL_INTERVAL_MS;
  Serial.println("f: Klappe von Hand + Foto; p: Motor-Foto; a/z: Auf/Zu; s: Endschalterstatus.");
}

// --- Messintervalle ---
void loop() {
  static bool rgbOffAfterSetup = false;
  if (!rgbOffAfterSetup) {
    disableBoardRgb();
    rgbOffAfterSetup = true;
  }
  uint32_t now=millis();
  if(now-soilAt>=SOIL_INTERVAL_MS) {
    soilAt=now;
    soil();
  }
  while (Serial.available()) {
    const int key = Serial.read();
    if(key=='s') Serial.printf("Endschalter: %d (-1 Fehler, 0 Mitte, 1 offen, 2 geschlossen)\n",limits());
    if(fotoPhase!=FotoPhase::Offen) continue;
    if((key=='a' || key=='z') && !motorFault) {
      if(!moveLid(key=='a')) failLid();
      else Serial.println("Endlage erreicht.");
    }
    if((key=='f' || key=='p') && !ready) Serial.println("Foto nicht moeglich: Kamera nicht bereit.");
    if ((key=='f' || (key=='p' && !motorFault)) && ready) {
      motorCycle=key=='p';
      requireClosed=motorCycle;
      if(motorCycle && !moveLid(false)) { failLid(); continue; }
      phaseSeit = millis();
      fotoPhase = FotoPhase::VorFoto;
      Serial.println("Foto in etwa 30 Sekunden.");
    }
  }
  now = millis();
  // Automatic photos never energize the motor. The closed switch must stay valid.
  if (ready && fotoPhase==FotoPhase::Offen &&
      (!photoTaken || now-photoAt>=SOIL_INTERVAL_MS) && limits()==2) {
    motorCycle=false;
    requireClosed=true;
    phaseSeit=now;
    fotoPhase=FotoPhase::VorFoto;
    Serial.println("Klappe geschlossen: automatisches Foto in etwa 30 Sekunden.");
  }
  if(requireClosed && fotoPhase!=FotoPhase::Offen && fotoPhase!=FotoPhase::NachFoto && limits()!=2) {
    if(motorCycle) failLid();
    else {
      light(false);
      fotoPhase=FotoPhase::Offen;
      Serial.println("Automatisches Foto abgebrochen: Klappe nicht sicher geschlossen.");
    }
  }
  if (fotoPhase == FotoPhase::VorFoto && now - phaseSeit >= KLAPPE_WARTEN_MS - LICHT_WARTEN_MS) {
    light(true);
    phaseSeit = now;
    fotoPhase = FotoPhase::LichtAn;
  } else if (fotoPhase == FotoPhase::LichtAn && now - phaseSeit >= LICHT_WARTEN_MS) {
    measure();
    fotoPhase=FotoPhase::NachFoto;
    phaseSeit=millis();
  } else if(fotoPhase==FotoPhase::NachFoto && now-phaseSeit>=1000) {
    if(motorCycle && !moveLid(true)) failLid();
    motorCycle=false;
    fotoPhase=FotoPhase::Offen;
    Serial.println("Aufnahme beendet; starte Speicherung und Upload.");
    photoTaken=true;
    photoAt=millis();
    sendPhoto();
  }
  static uint32_t lastReconnect = 0, lastRetry = 0;
  now = millis();
  if (*WLAN_NAME && WiFi.status()!=WL_CONNECTED && now-lastReconnect>=30000UL) {
    lastReconnect=now;
    WiFi.reconnect();
  }
  if (fotoPhase==FotoPhase::Offen && now-lastRetry>=15000UL) {
    lastRetry=now;
    retryUploads();
  }
  delay(20);
}
