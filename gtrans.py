#!/usr/bin/env python3

import speech_recognition as sr

r = sr.Recognizer()
with sr.AudioFile('/dev/shm/mic.wav') as source:
    audio = r.record(source, duration=60) 

command = r.recognize_google(audio)
print(command)
text_file = open("/dev/shm/gtrans.txt", "w")
text_file.write(command)
text_file.close()
