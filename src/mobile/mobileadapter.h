#pragma once
// Mobile Adapter GB prototype. The protocol is implemented by libmobile (REON Team, LGPL-3.0-or-later);
// this class only supplies the host side: serial bits, timers, sockets and the configuration file.
// Every method must be called on the emulation thread.
#include <QString>
#include <QByteArray>
#include <array>
#include <chrono>
#include <cstdint>
#include <functional>

struct mobile_adapter;
struct mobile_addr;
struct MobileAdapterConfig {
    QString configPath;          // 0x200-byte adapter EEPROM image
    QString dns1,dns2,relay;     // "a.b.c.d" or "a.b.c.d:port"; empty keeps the stored value
    unsigned p2pPort=0;          // 0 keeps libmobile's default (1027)
    // Adapters of one machine: adapter N listens on the P2P port + N-1, and a call to 127.0.0.N reaches it,
    // so two windows can phone each other although libmobile uses one port for calling and listening.
    unsigned slot=1;
    // DION account written into the adapter as Mobile Trainer's registration does; empty keeps the stored one.
    QString loginId,email;
};
class MobileAdapter {
public:
    explicit MobileAdapter(const MobileAdapterConfig&,std::function<void(QString)> log);
    ~MobileAdapter();
    MobileAdapter(const MobileAdapter&)=delete;
    MobileAdapter&operator=(const MobileAdapter&)=delete;
    // Serial port, bit by bit, as the SameBoy core reports it (the Game Boy is always the clock master).
    void startBit(bool bit);
    bool endBit();
    // Call at least every 100 ms.
    void loop();
    // TCP port this adapter accepts direct calls on (the P2P port moved by the window's slot).
    unsigned listenPort()const{return p2pPort_+slot_-1;}
    // Own phone number assigned by a relay server; empty without one.
    QString ownNumber()const{return ownNumber_;}
    // With a relay server every call goes through it, and IP-address numbers are not used.
    bool usesRelay()const;
    // Account stored in the adapter (registered by Mobile Trainer or written from the settings).
    QString storedLoginId()const;
    QString storedEmail()const;
    // Checks an account before it is written: empty when valid, otherwise the problem (in English).
    static QString checkAccount(const QString&loginId,const QString&email);
private:
    struct Socket{intptr_t fd=-1;bool udp=false,v6=false;};
    using Clock=std::chrono::steady_clock;
    mobile_adapter*adapter_=nullptr;
    std::function<void(QString)> log_;
    QByteArray config_;QString configPath_;
    std::array<Clock::time_point,4> timers_{};
    std::array<Socket,2> sockets_;
    unsigned slot_=1,p2pPort_=0;
    QString ownNumber_;
    uint8_t incoming_=0,outgoing_=0xD2;int bits_=0;bool serialEnabled_=false;
    void closeSocket(unsigned conn);
    static MobileAdapter*self(void*user){return static_cast<MobileAdapter*>(user);}
    static bool writeAccount(QByteArray&config,const QString&loginId,const QString&email);
    static bool parseAddress(const QString&text,unsigned defaultPort,mobile_addr&out);
    static bool sockOpen(void*,unsigned,int type,int addrtype,unsigned bindport);
    static int sockConnect(void*,unsigned,const mobile_addr*);
    static bool sockListen(void*,unsigned);
    static bool sockAccept(void*,unsigned);
    static int sockSend(void*,unsigned,const void*,unsigned,const mobile_addr*);
    static int sockRecv(void*,unsigned,void*,unsigned,mobile_addr*);
};
