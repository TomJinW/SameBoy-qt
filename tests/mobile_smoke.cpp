// Drives the Mobile Adapter bit by bit, as the core's serial callbacks do, and checks the handshake.
#include "../src/mobile/mobileadapter.h"
#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
static uint8_t exchange(MobileAdapter&adapter,uint8_t byte){
    uint8_t reply=0;
    for(int bit=7;bit>=0;--bit){adapter.startBit(byte&(1<<bit));reply=uint8_t((reply<<1)|(adapter.endBit()?1:0));}
    adapter.loop();return reply;
}
int main(int argc,char**argv){
    QCoreApplication app(argc,argv);QTemporaryDir dir;if(!dir.isValid())return 1;
    MobileAdapterConfig config;config.configPath=dir.filePath("mobile-adapter.bin");config.dns1="127.0.0.1";
    QStringList log;
    {
        MobileAdapter adapter(config,[&](QString line){log<<line;});
        // BEGIN_SESSION (0x10) with the "NINTENDO" payload.
        std::vector<uint8_t> packet{0x99,0x66,0x10,0x00,0x00,0x08,'N','I','N','T','E','N','D','O'};
        unsigned sum=0;for(size_t i=2;i<packet.size();++i)sum+=packet[i];
        packet.push_back(uint8_t(sum>>8));packet.push_back(uint8_t(sum));
        for(auto byte:packet)exchange(adapter,byte);
        const uint8_t device=exchange(adapter,0x81);   // console: CGB; adapter answers with its device ID
        const uint8_t ack=exchange(adapter,0x00);      // acknowledges the command with bit 7 flipped
        if(device!=0x88||ack!=0x90){std::fprintf(stderr,"handshake: device %02X ack %02X\n",device,ack);return 2;}
        // The reply follows while the console idles with 0x4B.
        std::vector<uint8_t> reply;for(int i=0;i<64&&reply.size()<16;++i){const auto byte=exchange(adapter,0x4B);if(!reply.empty()||byte==0x99)reply.push_back(byte);}
        if(reply.size()<16||reply[1]!=0x66||reply[2]!=0x90||reply[5]!=8||std::memcmp(&reply[6],"NINTENDO",8)){std::fprintf(stderr,"bad reply:");for(auto b:reply)std::fprintf(stderr," %02X",b);std::fprintf(stderr,"\n");for(auto&l:log)std::fprintf(stderr,"%s\n",qPrintable(l));return 3;}
    }
    {
        // Two adapters on one machine: number 2 waits for a call, number 1 dials 127.0.0.2.
        auto second=config;second.configPath=dir.filePath("mobile-adapter-2.bin");second.slot=2;
        QStringList calls;MobileAdapter caller(config,[&](QString line){calls<<"caller: "+line;}),callee(second,[&](QString line){calls<<"callee: "+line;});
        auto send=[](MobileAdapter&adapter,uint8_t command,const std::vector<uint8_t>&data){
            std::vector<uint8_t> packet{0x99,0x66,command,0x00,0x00,uint8_t(data.size())};packet.insert(packet.end(),data.begin(),data.end());
            unsigned sum=0;for(size_t i=2;i<packet.size();++i)sum+=packet[i];
            packet.push_back(uint8_t(sum>>8));packet.push_back(uint8_t(sum));
            for(auto byte:packet)exchange(adapter,byte);exchange(adapter,0x81);exchange(adapter,0x00);};
        // Returns the command byte of the reply, or 0 while the adapter is still busy.
        struct Reader{std::vector<uint8_t> bytes;uint8_t poll(MobileAdapter&adapter){
            const auto byte=exchange(adapter,0x4B);if(!bytes.empty()||byte==0x99)bytes.push_back(byte);
            if(bytes.size()>=6&&bytes.size()==size_t(6+bytes[5]+2)){exchange(adapter,0x81);exchange(adapter,uint8_t(bytes[2]^0x80));const auto command=bytes[2];bytes.clear();return command;}return 0;}};
        auto finish=[&](MobileAdapter&adapter){Reader reader;for(int i=0;i<4000;++i)if(const auto command=reader.poll(adapter))return command;return uint8_t(0);};
        const std::vector<uint8_t> hello{'N','I','N','T','E','N','D','O'};
        send(caller,0x10,hello);send(callee,0x10,hello);
        if(finish(caller)!=0x90||finish(callee)!=0x90){std::fprintf(stderr,"p2p: session did not start\n");return 5;}
        send(callee,0x14,{});
        std::vector<uint8_t> dial{0x00};for(char c:std::string("127000000002"))dial.push_back(uint8_t(c));
        // The callee must be listening before the call: libmobile starts a command a little after its packet.
        Reader callerReader,calleeReader;uint8_t called=0,answered=0;
        for(int i=0;i<2000&&!answered;++i)answered=calleeReader.poll(callee);
        send(caller,0x12,dial);
        for(int i=0;i<200000&&!(called&&answered);++i){if(!called)called=callerReader.poll(caller);if(!answered)answered=calleeReader.poll(callee);}
        if(called!=0x92||answered!=0x94){std::fprintf(stderr,"p2p: dial %02X, wait-call %02X\n",called,answered);for(auto&line:calls)std::fprintf(stderr,"%s\n",qPrintable(line));return 6;}
    }
    {
        // The account from the settings is written into a blank adapter, as Mobile Trainer would register it.
        if(MobileAdapter::checkAccount("g123456789","name@toolongdomain.dion.ne.jp").isEmpty()||MobileAdapter::checkAccount("g123456789","no-at-sign").isEmpty()
           ||!MobileAdapter::checkAccount("g123456789","test@abcd.dion.ne.jp").isEmpty()||!MobileAdapter::checkAccount({},{}).isEmpty()){std::fprintf(stderr,"account: checkAccount\n");return 7;}
        auto account=config;account.configPath=dir.filePath("mobile-adapter-account.bin");account.loginId="g123456789";account.email="test@abcd.dion.ne.jp";
        {MobileAdapter adapter(account,{});if(adapter.storedLoginId()!="g123456789"||adapter.storedEmail()!="test@abcd.dion.ne.jp"){std::fprintf(stderr,"account: stored values\n");return 8;}}
        QFile file(account.configPath);if(!file.open(QIODevice::ReadOnly)){std::fprintf(stderr,"account: not saved\n");return 9;}
        const auto bytes=file.readAll();const auto*b=reinterpret_cast<const uint8_t*>(bytes.constData());
        unsigned sum=0;for(int i=0;i<0xBE;++i)sum+=b[i];
        const bool ok=bytes.size()>=0xC0&&b[0]=='M'&&b[1]=='A'&&b[2]==0x81&&b[4]==210&&b[5]==196&&b[8]==210&&b[9]==141
            &&!std::memcmp(b+0x0C,"g123456789",11)&&!std::memcmp(b+0x2C,"test@abcd.dion.ne.jp",21)
            &&!std::memcmp(b+0x4A,"mail.abcd.dion.ne.jp",20)&&!std::memcmp(b+0x5E,"pop.abcd.dion.ne.jp",20)
            &&b[0x76]==0xA9&&b[0x77]==0x67&&!std::memcmp(b+0x7E,"DION PDC/CDMAONE",16)&&b[0x8E]==0xFF&&b[0xA6]==0xFF
            &&b[0xBE]==uint8_t(sum>>8)&&b[0xBF]==uint8_t(sum);
        if(!ok){std::fprintf(stderr,"account: bad adapter data\n");return 10;}
    }
    if(log.isEmpty()){std::fprintf(stderr,"no debug log\n");return 4;}
    std::printf("mobile-smoke ok (%d log lines)\n",int(log.size()));
    return 0;
}
