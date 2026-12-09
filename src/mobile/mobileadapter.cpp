#include "mobileadapter.h"
#include <QFile>
#include <QSaveFile>
#include <QStringList>
#include <cstdlib>
#include <cstring>
extern "C" {
#include <mobile.h>
}
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using socklen_type=int;
static int lastError(){return WSAGetLastError();}
static bool wouldBlock(int e){return e==WSAEWOULDBLOCK||e==WSAEINPROGRESS||e==WSAEALREADY||e==WSAEINVAL;}
static bool isConnected(int e){return e==WSAEISCONN;}
static bool isReset(int e){return e==WSAECONNRESET||e==WSAECONNABORTED;}
static void closeFd(intptr_t fd){closesocket(SOCKET(fd));}
static void setNonBlocking(intptr_t fd){u_long on=1;ioctlsocket(SOCKET(fd),FIONBIO,&on);}
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
using socklen_type=socklen_t;
static int lastError(){return errno;}
static bool wouldBlock(int e){return e==EWOULDBLOCK||e==EAGAIN||e==EINPROGRESS||e==EALREADY;}
static bool isConnected(int e){return e==EISCONN;}
static bool isReset(int e){return e==ECONNRESET||e==EPIPE;}
static void closeFd(intptr_t fd){::close(int(fd));}
static void setNonBlocking(intptr_t fd){fcntl(int(fd),F_SETFL,fcntl(int(fd),F_GETFL,0)|O_NONBLOCK);}
#endif
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
namespace {
#ifdef _WIN32
using native_socket=SOCKET;
#else
using native_socket=int;
#endif
socklen_type toNative(const mobile_addr*addr,sockaddr_storage&storage){
    std::memset(&storage,0,sizeof storage);
    if(addr->type==MOBILE_ADDRTYPE_IPV4){
        const auto*a=reinterpret_cast<const mobile_addr4*>(addr);auto*s=reinterpret_cast<sockaddr_in*>(&storage);
        s->sin_family=AF_INET;s->sin_port=htons(uint16_t(a->port));std::memcpy(&s->sin_addr,a->host,4);return sizeof(sockaddr_in);
    }
    if(addr->type==MOBILE_ADDRTYPE_IPV6){
        const auto*a=reinterpret_cast<const mobile_addr6*>(addr);auto*s=reinterpret_cast<sockaddr_in6*>(&storage);
        s->sin6_family=AF_INET6;s->sin6_port=htons(uint16_t(a->port));std::memcpy(&s->sin6_addr,a->host,16);return sizeof(sockaddr_in6);
    }
    return 0;
}
void fromNative(const sockaddr_storage&storage,mobile_addr*addr){
    if(storage.ss_family==AF_INET){
        const auto*s=reinterpret_cast<const sockaddr_in*>(&storage);auto*a=reinterpret_cast<mobile_addr4*>(addr);
        a->type=MOBILE_ADDRTYPE_IPV4;a->port=ntohs(s->sin_port);std::memcpy(a->host,&s->sin_addr,4);
    }else if(storage.ss_family==AF_INET6){
        const auto*s=reinterpret_cast<const sockaddr_in6*>(&storage);auto*a=reinterpret_cast<mobile_addr6*>(addr);
        a->type=MOBILE_ADDRTYPE_IPV6;a->port=ntohs(s->sin6_port);std::memcpy(a->host,&s->sin6_addr,16);
    }
}
}
bool MobileAdapter::parseAddress(const QString&text,unsigned defaultPort,mobile_addr&out){
    // IPv4 only in the prototype: "a.b.c.d" or "a.b.c.d:port".
    const auto parts=text.trimmed().split(':');if(parts.isEmpty()||parts.size()>2)return false;
    unsigned port=defaultPort;if(parts.size()==2){bool ok=false;port=parts[1].toUInt(&ok);if(!ok||!port||port>65535)return false;}
    const auto octets=parts[0].split('.');if(octets.size()!=4)return false;
    auto*a=reinterpret_cast<mobile_addr4*>(&out);std::memset(&out,0,sizeof out);a->type=MOBILE_ADDRTYPE_IPV4;a->port=port;
    for(int i=0;i<4;++i){bool ok=false;const unsigned value=octets[i].toUInt(&ok);if(!ok||value>255)return false;a->host[i]=uint8_t(value);}
    return true;
}
// Game-visible configuration (the adapter's EEPROM, as Mobile Trainer writes it):
//   0x00 "MA", 0x02 flags, 0x04/0x08 DNS servers, 0x0C login ID (32), 0x2C mail address (30),
//   0x4A SMTP server (20), 0x5E POP server (24), 0x76 three access points (8-byte BCD number + 16-byte name),
//   0xBE checksum: big-endian sum of bytes 0x00-0xBD. libmobile keeps its own settings from 0x100 on.
namespace {
constexpr int loginOffset=0x0C,loginSize=0x20,emailOffset=0x2C,emailSize=0x1E,smtpOffset=0x4A,smtpSize=0x14,popOffset=0x5E,popSize=0x18,checksumOffset=0xBE;
QString field(const QByteArray&config,int offset,int size){return QString::fromLatin1(config.mid(offset,size).split('\0').value(0));}
void putField(QByteArray&config,int offset,int size,const QByteArray&value){std::memset(config.data()+offset,0,size_t(size));std::memcpy(config.data()+offset,value.constData(),size_t(qMin<qsizetype>(value.size(),size)));}
}
QString MobileAdapter::storedLoginId()const{return config_.startsWith("MA")?field(config_,loginOffset,loginSize):QString();}
QString MobileAdapter::storedEmail()const{return config_.startsWith("MA")?field(config_,emailOffset,emailSize):QString();}
// The messages are plain English; the settings dialog translates them (their limits are the field sizes above).
QString MobileAdapter::checkAccount(const QString&loginId,const QString&email){
    static_assert(loginSize==32&&emailSize==30&&smtpSize-5==15);
    auto printable=[](const QString&text){for(const auto c:text)if(c.unicode()<0x21||c.unicode()>0x7E)return false;return true;};
    if(!loginId.isEmpty()&&(!printable(loginId)||loginId.size()>loginSize))return "The login ID must be up to 32 ASCII letters, digits or symbols.";
    if(email.isEmpty())return {};
    const auto at=email.indexOf('@');const auto domain=email.mid(at+1);
    if(!printable(email)||at<1||at!=email.lastIndexOf('@')||domain.isEmpty()||email.size()>emailSize)return "The mail address must look like name@domain, up to 30 ASCII characters.";
    // The adapter keeps "mail.<domain>" and "pop.<domain>" in fixed-size fields.
    if(domain.size()>smtpSize-5)return "The mail domain can be at most 15 characters (for example xxxx.dion.ne.jp).";
    return {};
}
bool MobileAdapter::writeAccount(QByteArray&config,const QString&loginId,const QString&email){
    if(loginId.isEmpty()&&email.isEmpty())return false;
    const QByteArray before=config;
    if(!config.startsWith("MA")){
        // Blank adapter: the header, DION's DNS servers and the DION access point, as Mobile Trainer registers them.
        std::memset(config.data(),0,size_t(checksumOffset+2));
        const uint8_t header[]={'M','A',0x81,0x00,210,196,3,183,210,141,112,163};std::memcpy(config.data(),header,sizeof header);
        const uint8_t dion[]={0xA9,0x67,0x7F,0x00,0x00,0xF0,0x00,0x00};std::memcpy(config.data()+0x76,dion,sizeof dion);
        putField(config,0x7E,16,"DION PDC/CDMAONE");
        for(int slot=1;slot<3;++slot)std::memset(config.data()+0x76+slot*0x18,0xFF,8);
    }
    if(!loginId.isEmpty())putField(config,loginOffset,loginSize,loginId.toLatin1());
    if(!email.isEmpty()){
        const auto domain=email.mid(email.indexOf('@')+1).toLatin1();
        putField(config,emailOffset,emailSize,email.toLatin1());
        putField(config,smtpOffset,smtpSize,"mail."+domain);putField(config,popOffset,popSize,"pop."+domain);
    }
    unsigned sum=0;for(int i=0;i<checksumOffset;++i)sum+=uint8_t(config[i]);
    config[checksumOffset]=char((sum>>8)&0xFF);config[checksumOffset+1]=char(sum&0xFF);
    return config!=before;
}
bool MobileAdapter::usesRelay()const{mobile_addr relay{};mobile_config_get_relay(adapter_,&relay);return relay.type!=MOBILE_ADDRTYPE_NONE;}
MobileAdapter::MobileAdapter(const MobileAdapterConfig&config,std::function<void(QString)> log):log_(std::move(log)),configPath_(config.configPath),slot_(config.slot?config.slot:1){
#ifdef _WIN32
    WSADATA data;WSAStartup(MAKEWORD(2,2),&data);
#endif
    config_=QByteArray(MOBILE_CONFIG_SIZE,'\0');
    if(QFile file(configPath_);file.open(QIODevice::ReadOnly)){const auto stored=file.read(MOBILE_CONFIG_SIZE);std::memcpy(config_.data(),stored.constData(),size_t(stored.size()));}
    if(checkAccount(config.loginId,config.email).isEmpty()&&writeAccount(config_,config.loginId,config.email)){
        QSaveFile file(configPath_);if(!(file.open(QIODevice::WriteOnly)&&file.write(config_)==config_.size()&&file.commit())&&log_)log_("Could not save the adapter configuration: "+file.errorString());
    }
    timers_.fill(Clock::now());
    adapter_=mobile_new(this);
    mobile_def_debug_log(adapter_,[](void*user,const char*line){if(self(user)->log_)self(user)->log_(QString::fromUtf8(line));});
    mobile_def_serial_disable(adapter_,[](void*user){auto*m=self(user);m->serialEnabled_=false;m->bits_=0;m->incoming_=0;});
    mobile_def_serial_enable(adapter_,[](void*user,bool){auto*m=self(user);m->serialEnabled_=true;m->bits_=0;m->incoming_=0;m->outgoing_=MOBILE_SERIAL_IDLE_BYTE;});
    mobile_def_config_read(adapter_,[](void*user,void*dest,uintptr_t offset,size_t size){
        if(offset+size>size_t(MOBILE_CONFIG_SIZE))return false;std::memcpy(dest,self(user)->config_.constData()+offset,size);return true;});
    mobile_def_config_write(adapter_,[](void*user,const void*src,uintptr_t offset,size_t size){
        auto*m=self(user);if(offset+size>size_t(MOBILE_CONFIG_SIZE))return false;std::memcpy(m->config_.data()+offset,src,size);
        QSaveFile file(m->configPath_);return file.open(QIODevice::WriteOnly)&&file.write(m->config_)==m->config_.size()&&file.commit();});
    // Prototype: wall-clock timers. libmobile asks for the emulated console's time, so timeouts are off
    // while fast-forwarding, in slow motion or paused.
    mobile_def_time_latch(adapter_,[](void*user,unsigned timer){if(timer<4)self(user)->timers_[timer]=Clock::now();});
    mobile_def_time_check_ms(adapter_,[](void*user,unsigned timer,unsigned ms){
        return timer<4&&Clock::now()-self(user)->timers_[timer]>=std::chrono::milliseconds(ms);});
    mobile_def_sock_open(adapter_,[](void*user,unsigned conn,mobile_socktype type,mobile_addrtype addrtype,unsigned port){return sockOpen(user,conn,int(type),int(addrtype),port);});
    mobile_def_sock_close(adapter_,[](void*user,unsigned conn){self(user)->closeSocket(conn);});
    mobile_def_sock_connect(adapter_,sockConnect);
    mobile_def_sock_listen(adapter_,sockListen);
    mobile_def_sock_accept(adapter_,sockAccept);
    mobile_def_sock_send(adapter_,sockSend);
    mobile_def_sock_recv(adapter_,sockRecv);
    mobile_def_update_number(adapter_,[](void*user,mobile_number type,const char*number){
        if(type==MOBILE_NUMBER_USER)self(user)->ownNumber_=number?QString::fromLatin1(number):QString();
        if(self(user)->log_)self(user)->log_(QString("%1 number: %2").arg(type==MOBILE_NUMBER_USER?"Own":"Peer",number?QString::fromLatin1(number):QString("(none)")));});
    mobile_config_load(adapter_);
    mobile_config_set_device(adapter_,MOBILE_ADAPTER_BLUE,true);
    mobile_addr address;
    if(!config.dns1.isEmpty()&&parseAddress(config.dns1,MOBILE_DNS_PORT,address))mobile_config_set_dns(adapter_,&address,MOBILE_DNS1);
    if(!config.dns2.isEmpty()&&parseAddress(config.dns2,MOBILE_DNS_PORT,address))mobile_config_set_dns(adapter_,&address,MOBILE_DNS2);
    if(!config.relay.isEmpty()&&parseAddress(config.relay,MOBILE_DEFAULT_RELAY_PORT,address))mobile_config_set_relay(adapter_,&address);
    if(config.p2pPort&&config.p2pPort<=65535)mobile_config_set_p2p_port(adapter_,config.p2pPort);
    mobile_config_get_p2p_port(adapter_,&p2pPort_);
    mobile_start(adapter_);
}
MobileAdapter::~MobileAdapter(){
    mobile_stop(adapter_);
    for(unsigned conn=0;conn<sockets_.size();++conn)closeSocket(conn);
    std::free(adapter_);
#ifdef _WIN32
    WSACleanup();
#endif
}
void MobileAdapter::loop(){mobile_loop(adapter_);}
void MobileAdapter::startBit(bool bit){if(bits_<8)incoming_=uint8_t((incoming_<<1)|(bit?1:0));}
bool MobileAdapter::endBit(){
    // The adapter answers each byte with the reply it prepared after the previous one.
    const bool bit=outgoing_&(0x80>>bits_);
    if(++bits_==8){
        bits_=0;const uint8_t received=incoming_;incoming_=0;
        outgoing_=serialEnabled_?mobile_transfer(adapter_,received):uint8_t(MOBILE_SERIAL_IDLE_BYTE);
        mobile_loop(adapter_);
    }
    return bit;
}
void MobileAdapter::closeSocket(unsigned conn){if(conn<sockets_.size()&&sockets_[conn].fd!=-1){closeFd(sockets_[conn].fd);sockets_[conn]={};}}
bool MobileAdapter::sockOpen(void*user,unsigned conn,int type,int addrtype,unsigned bindport){
    auto*m=self(user);if(conn>=m->sockets_.size()||m->sockets_[conn].fd!=-1)return false;
    const bool udp=type==MOBILE_SOCKTYPE_UDP,v6=addrtype==MOBILE_ADDRTYPE_IPV6;
    const auto fd=::socket(v6?AF_INET6:AF_INET,udp?SOCK_DGRAM:SOCK_STREAM,udp?IPPROTO_UDP:IPPROTO_TCP);
#ifdef _WIN32
    if(fd==INVALID_SOCKET)return false;
#else
    if(fd<0)return false;
#endif
    int on=1;setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,reinterpret_cast<const char*>(&on),sizeof on);
#ifdef SO_NOSIGPIPE
    setsockopt(fd,SOL_SOCKET,SO_NOSIGPIPE,reinterpret_cast<const char*>(&on),sizeof on);
#endif
    if(!udp)setsockopt(fd,IPPROTO_TCP,TCP_NODELAY,reinterpret_cast<const char*>(&on),sizeof on);
    setNonBlocking(intptr_t(fd));
    if(!udp&&bindport&&bindport==m->p2pPort_&&bindport+m->slot_-1<=65535)bindport+=m->slot_-1;
    sockaddr_storage local{};socklen_type length;
    if(v6){auto*s=reinterpret_cast<sockaddr_in6*>(&local);s->sin6_family=AF_INET6;s->sin6_port=htons(uint16_t(bindport));length=sizeof(sockaddr_in6);}
    else{auto*s=reinterpret_cast<sockaddr_in*>(&local);s->sin_family=AF_INET;s->sin_port=htons(uint16_t(bindport));length=sizeof(sockaddr_in);}
    if(::bind(fd,reinterpret_cast<sockaddr*>(&local),length)!=0){closeFd(intptr_t(fd));return false;}
    m->sockets_[conn]={intptr_t(fd),udp,v6};return true;
}
int MobileAdapter::sockConnect(void*user,unsigned conn,const mobile_addr*addr){
    auto*m=self(user);if(conn>=m->sockets_.size()||m->sockets_[conn].fd==-1)return -1;
    mobile_addr target=*addr;
    if(auto*a=reinterpret_cast<mobile_addr4*>(&target);!m->sockets_[conn].udp&&a->type==MOBILE_ADDRTYPE_IPV4&&a->port==m->p2pPort_
        &&a->host[0]==127&&a->host[1]==0&&a->host[2]==0&&a->host[3]>=1&&a->port+a->host[3]-1<=65535){a->port+=a->host[3]-1;a->host[3]=1;}
    sockaddr_storage remote;const auto length=toNative(&target,remote);if(!length)return -1;
    if(::connect(native_socket(m->sockets_[conn].fd),reinterpret_cast<sockaddr*>(&remote),length)==0)return 1;
    const int error=lastError();if(isConnected(error))return 1;if(wouldBlock(error))return 0;
    if(m->log_)m->log_(QString("Socket %1: connect failed (error %2)").arg(conn).arg(error));return -1;
}
bool MobileAdapter::sockListen(void*user,unsigned conn){
    auto*m=self(user);return conn<m->sockets_.size()&&m->sockets_[conn].fd!=-1&&::listen(native_socket(m->sockets_[conn].fd),1)==0;
}
bool MobileAdapter::sockAccept(void*user,unsigned conn){
    auto*m=self(user);if(conn>=m->sockets_.size()||m->sockets_[conn].fd==-1)return false;
    const auto fd=::accept(native_socket(m->sockets_[conn].fd),nullptr,nullptr);
#ifdef _WIN32
    if(fd==INVALID_SOCKET)return false;
#else
    if(fd<0)return false;
#endif
    int on=1;setsockopt(fd,IPPROTO_TCP,TCP_NODELAY,reinterpret_cast<const char*>(&on),sizeof on);
#ifdef SO_NOSIGPIPE
    setsockopt(fd,SOL_SOCKET,SO_NOSIGPIPE,reinterpret_cast<const char*>(&on),sizeof on);
#endif
    setNonBlocking(intptr_t(fd));closeFd(m->sockets_[conn].fd);m->sockets_[conn].fd=intptr_t(fd);return true;
}
int MobileAdapter::sockSend(void*user,unsigned conn,const void*data,unsigned size,const mobile_addr*addr){
    auto*m=self(user);if(conn>=m->sockets_.size()||m->sockets_[conn].fd==-1)return -1;
    const auto&socket=m->sockets_[conn];sockaddr_storage remote;socklen_type length=0;
    if(socket.udp&&addr){length=toNative(addr,remote);if(!length)return -1;}
    const auto sent=::sendto(native_socket(socket.fd),static_cast<const char*>(data),size,MSG_NOSIGNAL,length?reinterpret_cast<sockaddr*>(&remote):nullptr,length);
    if(sent>=0)return int(sent);
    return wouldBlock(lastError())?0:-1;
}
int MobileAdapter::sockRecv(void*user,unsigned conn,void*data,unsigned size,mobile_addr*addr){
    auto*m=self(user);if(conn>=m->sockets_.size()||m->sockets_[conn].fd==-1)return -1;
    const auto&socket=m->sockets_[conn];
    // A null buffer only asks whether the connection is still alive.
    char probe;sockaddr_storage remote{};socklen_type length=sizeof remote;
    long long received;
    if(data)received=::recvfrom(native_socket(socket.fd),static_cast<char*>(data),size,0,reinterpret_cast<sockaddr*>(&remote),&length);
    else received=::recv(native_socket(socket.fd),&probe,1,MSG_PEEK);
    if(received<0){const int error=lastError();if(wouldBlock(error))return 0;return isReset(error)?-2:-1;}
    // An orderly shutdown reads as zero bytes on TCP; UDP may carry empty datagrams.
    if(received==0&&!socket.udp)return -2;
    if(!data)return 0;
    if(addr&&received>0&&length>0)fromNative(remote,addr);
    return int(received);
}
