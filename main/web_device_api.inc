static char *web_receive(httpd_req_t *req,int limit) {
    if(req->content_len<=0 || req->content_len>limit)return NULL;
    char *buf=calloc(1,req->content_len+1);if(!buf)return NULL;
    int used=0;while(used<req->content_len){int n=httpd_req_recv(req,buf+used,req->content_len-used);if(n<=0){free(buf);return NULL;}used+=n;}return buf;
}
static esp_err_t web_file_send(httpd_req_t *req,const char *path) {
    FILE *f=fopen(path,"rb");if(!f)return httpd_resp_send_err(req,HTTPD_404_NOT_FOUND,"Not found");
    httpd_resp_set_type(req,"application/octet-stream");httpd_resp_set_hdr(req,"Cache-Control","no-store");
    char buf[1024];size_t n;esp_err_t err=ESP_OK;
    while((n=fread(buf,1,sizeof(buf),f))>0){err=httpd_resp_send_chunk(req,buf,n);if(err!=ESP_OK)break;}
    fclose(f);if(err==ESP_OK)err=httpd_resp_send_chunk(req,NULL,0);return err;
}
static esp_err_t web_local_api(httpd_req_t *req) {
    if(!web_authorized(req))return ESP_OK;
    if(bsp_audio_get_max_volume()!=100)bsp_audio_set_max_volume(100);
    g_prof.max_volume=100; /* Screen pairing code required on every request. */
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    if(!strncmp(req->uri,"/api/card/image",15)) {
        char query[48],kind[16];bool qr=httpd_req_get_url_query_str(req,query,sizeof(query))==ESP_OK && httpd_query_key_value(query,"kind",kind,sizeof(kind))==ESP_OK && !strcmp(kind,"qr");
        char path[128],tmp[144],backup[144];snprintf(path,sizeof(path),"%s/%s",bsp_storage_get_root(),qr?"namecard-qr.bin":"namecard.bin");
        if(req->method==HTTP_GET)return web_file_send(req,path);
        int expected=qr?2048:11136;
        if(req->content_len!=expected || !bsp_sdcard_is_mounted())return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Image size invalid or SD unavailable");
        char *data=web_receive(req,expected);if(!data)return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Incomplete image");
        snprintf(tmp,sizeof(tmp),"%s.tmp",path);snprintf(backup,sizeof(backup),"%s.bak",path);
        FILE *f=fopen(tmp,"wb");bool ok=f && fwrite(data,1,expected,f)==expected && fflush(f)==0 && fsync(fileno(f))==0;
        if(f && fclose(f)!=0)ok=false;
        free(data);
        if(ok){remove(backup);bool old=rename(path,backup)==0;ok=rename(tmp,path)==0;if(!ok && old)rename(backup,path);if(ok)remove(backup);}
        if(!ok){remove(tmp);return httpd_resp_send_err(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Image save failed");}
    } else if(!strcmp(req->uri,"/api/card")) {
        if(req->method==HTTP_GET){char *json=app_namecard_web_get();httpd_resp_set_type(req,"application/json");esp_err_t err=httpd_resp_sendstr(req,json?json:"{}");free(json);return err;}
        char *json=web_receive(req,2048);bool ok=json && app_namecard_web_save(json);free(json);
        if(!ok)return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Invalid fields or save failure");
    } else if(!strcmp(req->uri,"/api/device")) {
        if(req->method==HTTP_GET){bsp_rtc_time_t t;bsp_rtc_get_time(&t);char body[256];snprintf(body,sizeof(body),"{\"volume\":%d,\"max_volume\":%d,\"flip\":%d,\"year\":%u,\"month\":%u,\"day\":%u,\"hour\":%u,\"minute\":%u,\"second\":%u}",bsp_audio_get_volume(),bsp_audio_get_max_volume(),g_prof.flip_180,t.year,t.month,t.day,t.hour,t.minute,t.second);httpd_resp_set_type(req,"application/json");return httpd_resp_sendstr(req,body);}
        char *body=web_receive(req,1024);cJSON *j=body?cJSON_Parse(body):NULL;free(body);
        if(!cJSON_IsObject(j)){cJSON_Delete(j);return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Invalid JSON");}
        cJSON *vol=cJSON_GetObjectItem(j,"volume"),*flip=cJSON_GetObjectItem(j,"flip"),*clock=cJSON_GetObjectItem(j,"utc");
        if((vol && (!cJSON_IsNumber(vol)||vol->valuedouble!=vol->valueint||vol->valueint<0||vol->valueint>g_prof.max_volume)) || (flip && !cJSON_IsBool(flip)) || (clock && (!cJSON_IsNumber(clock)||clock->valuedouble<1577836800||clock->valuedouble>4102444799.0))){cJSON_Delete(j);return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Invalid setting");}
        if(vol){g_prof.volume=vol->valueint;bsp_audio_set_volume(g_prof.volume);}
        if(flip)g_prof.flip_180=cJSON_IsTrue(flip);
        if(clock){time_t stamp=(time_t)clock->valuedouble;struct tm t;gmtime_r(&stamp,&t);bsp_rtc_time_t rtc={.year=t.tm_year+1900,.month=t.tm_mon+1,.day=t.tm_mday,.hour=t.tm_hour,.minute=t.tm_min,.second=t.tm_sec};bsp_rtc_set_time(&rtc);}
        app_profile_save();
        ESP_LOGI(TAG,"Web volume saved=%d max=%d",bsp_audio_get_volume(),bsp_audio_get_max_volume());
        cJSON_Delete(j);
    } else if(!strcmp(req->uri,"/api/recordings")) {
        char path[128];snprintf(path,sizeof(path),"%s/rec",bsp_storage_get_root());DIR *dir=opendir(path);cJSON *list=cJSON_CreateArray();struct dirent *e;int count=0;
        if(dir){while((e=readdir(dir)) && count<100){size_t len=strlen(e->d_name);if(len<5||strcasecmp(e->d_name+len-4,".wav"))continue;char full[384];snprintf(full,sizeof(full),"%s/%s",path,e->d_name);struct stat st;if(stat(full,&st)!=0)continue;cJSON *item=cJSON_CreateObject();cJSON_AddStringToObject(item,"name",e->d_name);cJSON_AddNumberToObject(item,"size",st.st_size);cJSON_AddItemToArray(list,item);count++;}closedir(dir);}
        char *json=cJSON_PrintUnformatted(list);cJSON_Delete(list);httpd_resp_set_type(req,"application/json");esp_err_t err=httpd_resp_sendstr(req,json?json:"[]");free(json);return err;
    } else if(!strncmp(req->uri,"/api/download",13)) {
        char query[384],encoded[288],name[288],kind[16];
        if(httpd_req_get_url_query_str(req,query,sizeof(query))!=ESP_OK || httpd_query_key_value(query,"name",encoded,sizeof(encoded))!=ESP_OK)return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Missing name");
        int j=0;for(int i=0;encoded[i] && j<(int)sizeof(name)-1;i++){
            if(encoded[i]=='%' && encoded[i+1] && encoded[i+2] && isxdigit((unsigned char)encoded[i+1]) && isxdigit((unsigned char)encoded[i+2])){char hex[3]={encoded[i+1],encoded[i+2],0};char ch=(char)strtol(hex,NULL,16);if(!ch)return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Invalid name");name[j++]=ch;i+=2;}else name[j++]=encoded[i];
        }name[j]=0;
        if(!name[0]||strstr(name,"..")||strchr(name,'/')||strchr(name,'\\')||strchr(name,'\r')||strchr(name,'\n'))return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Invalid name");
        bool rec=httpd_query_key_value(query,"kind",kind,sizeof(kind))==ESP_OK && !strcmp(kind,"rec");char path[384];snprintf(path,sizeof(path),"%s/%s%s",rec?bsp_storage_get_root():bsp_storage_get_stories_dir(),rec?"rec/":"",name);return web_file_send(req,path);
    } else return httpd_resp_send_err(req,HTTPD_404_NOT_FOUND,"Not found");
    httpd_resp_set_type(req,"application/json");return httpd_resp_sendstr(req,"{\"ok\":true}");
}